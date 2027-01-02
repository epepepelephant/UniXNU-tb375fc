#!/usr/bin/env python3
"""Seal CI build outputs for the operator's public recipient certificate.

Every output file is encrypted with OpenSSL CMS AuthEnvelopedData
(AES-256-GCM, RSA-OAEP-SHA256) to ci/recipient.pem before it is uploaded as a
workflow artifact.  The plaintext never leaves the runner.  A plaintext
manifest.json records only identities, sizes and SHA-256 digests; it is
checked by ci/unseal.py on the operator's machine.

Modes
-----
bundle (default):
    --file kernel/kernel.macho=/abs/out/kernel/kernel.macho ... --out DIR
    All files are packed into outputs.tar.gz and encrypted once to
    outputs.tar.gz.cms.

per-file (--cms-per-file):
    --file userdata-root.json=/abs/userdata-root.json \
    --chunk-prefix "ud-part=" /tmp/ud-part-* \
    --out DIR
    Every --file becomes <logical>.cms and every chunk becomes <name>.cms, so
    large streams can be downloaded, decrypted and verified part by part.

Environment: GITHUB_REPOSITORY, GITHUB_SHA, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT
(written to the manifest and cross-checked by unseal.py); OPENSSL overrides
the openssl binary (default: openssl).  No private key is ever used here.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile

ENCRYPTION = 'OpenSSL CMS AuthEnvelopedData / AES-256-GCM / RSA-OAEP-SHA256'
IDENTITY_KEYS = ('GITHUB_REPOSITORY', 'GITHUB_SHA', 'GITHUB_RUN_ID', 'GITHUB_RUN_ATTEMPT')
LOGICAL_RE = re.compile(r'^[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*$')


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def fail(message):
    raise SystemExit(f'seal-outputs: {message}')


def check_logical(name):
    if not LOGICAL_RE.match(name) or any(part in ('.', '..') for part in name.split('/')):
        fail(f'unsafe logical file name: {name!r}')
    return name


def parse_meta(items):
    meta = {}
    for item in items or []:
        key, sep, value = item.partition('=')
        if not sep or not key:
            fail(f'--meta expects KEY=VALUE, got {item!r}')
        meta[key] = value
    return meta


def encrypt(certificate, source, destination, openssl):
    destination.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([openssl, 'cms', '-encrypt', '-binary', '-aes-256-gcm',
                    '-in', str(source), '-out', str(destination),
                    '-outform', 'DER', '-recip', str(certificate),
                    '-keyopt', 'rsa_padding_mode:oaep',
                    '-keyopt', 'rsa_oaep_md:sha256'], check=True)


def ciphertext_entry(path):
    return {'sha256': sha256(path), 'size': path.stat().st_size}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--recipient', required=True, type=Path,
                        help='public recipient certificate (ci/recipient.pem)')
    parser.add_argument('--out', required=True, type=Path,
                        help='new directory for the sealed artifact')
    parser.add_argument('--file', action='append', default=[], metavar='LOGICAL=PATH',
                        help='plaintext output to seal (repeatable)')
    parser.add_argument('--chunk-prefix', nargs='+', metavar='PREFIX=CHUNK...',
                        help='per-file mode: chunk files whose basenames start with PREFIX')
    parser.add_argument('--chunk-stream', default='userdata-root.img.zst',
                        help='logical name of the concatenated chunk stream')
    parser.add_argument('--cms-per-file', action='store_true',
                        help='encrypt every file/chunk separately instead of one bundle')
    parser.add_argument('--meta', action='append', default=[], metavar='KEY=VALUE',
                        help='extra manifest metadata (repeatable)')
    parser.add_argument('--framework-revision',
                        help='UniXNU commit SHA or path to file holding it '
                             '(default: ci/framework-revision)')
    args = parser.parse_args()

    certificate = args.recipient.resolve()
    if not certificate.is_file():
        fail(f'recipient certificate not found: {certificate}')
    openssl = os.environ.get('OPENSSL', 'openssl')
    identity = {}
    for key in IDENTITY_KEYS:
        value = os.environ.get(key, '').strip()
        if not value:
            fail(f'environment variable {key} is required')
        identity[key] = value

    files = {}
    for item in args.file:
        logical, sep, path_text = item.partition('=')
        if not sep or not path_text:
            fail(f'--file expects LOGICAL=PATH, got {item!r}')
        logical = check_logical(logical)
        if logical in files:
            fail(f'duplicate logical file: {logical}')
        path = Path(path_text).resolve()
        if not path.is_file():
            fail(f'input file not found: {path}')
        files[logical] = {'path': path, 'sha256': sha256(path), 'size': path.stat().st_size}

    chunks = []
    prefix = None
    if args.chunk_prefix:
        if len(args.chunk_prefix) < 2:
            fail('--chunk-prefix needs PREFIX= and at least one chunk file')
        spec = args.chunk_prefix[0]
        if not spec.endswith('='):
            fail('--chunk-prefix expects PREFIX= as its first value')
        prefix = spec[:-1]
        if not prefix or '/' in prefix:
            fail(f'invalid chunk prefix: {prefix!r}')
        for item in args.chunk_prefix[1:]:
            path = Path(item).resolve()
            if not path.is_file():
                fail(f'chunk file not found: {path}')
            name = path.name
            if not name.startswith(prefix):
                fail(f'chunk {name!r} does not start with prefix {prefix!r}')
            if any(c['name'] == name for c in chunks):
                fail(f'duplicate chunk name: {name}')
            chunks.append({'name': name, 'path': path, 'sha256': sha256(path),
                           'size': path.stat().st_size})
        chunks.sort(key=lambda c: c['name'])
        if not args.cms_per_file:
            fail('--chunk-prefix requires --cms-per-file')
    if not files and not chunks:
        fail('nothing to seal: pass --file and/or --chunk-prefix')
    if args.cms_per_file and not files and not chunks:
        fail('--cms-per-file needs --file or --chunk-prefix')

    out = args.out
    out.mkdir(parents=True, exist_ok=False)

    manifest = dict(identity)
    if args.framework_revision:
        fw_path = Path(args.framework_revision)
        if fw_path.is_file():
            manifest['framework_revision'] = fw_path.read_text().strip()
        else:
            manifest['framework_revision'] = args.framework_revision.strip()
    else:
        framework_file = (Path(__file__).resolve().parent / 'framework-revision').resolve()
        if framework_file.is_file():
            manifest['framework_revision'] = framework_file.read_text().strip()
    manifest['meta'] = parse_meta(args.meta)
    manifest['mode'] = 'per-file' if args.cms_per_file else 'bundle'
    manifest['encryption'] = ENCRYPTION
    manifest['certificate_sha256'] = sha256(certificate)
    manifest['files'] = {name: {'sha256': entry['sha256'], 'size': entry['size']}
                         for name, entry in files.items()}
    manifest['ciphertexts'] = {}

    if args.cms_per_file:
        for logical, entry in files.items():
            cipher_name = logical.replace('/', '__') + '.cms'
            destination = out / cipher_name
            encrypt(certificate, entry['path'], destination, openssl)
            manifest['files'][logical]['ciphertext'] = cipher_name
            manifest['ciphertexts'][cipher_name] = ciphertext_entry(destination)
        if chunks:
            stream_sha = hashlib.sha256()
            stream_size = 0
            parts = []
            for chunk in chunks:
                cipher_name = chunk['name'] + '.cms'
                destination = out / cipher_name
                encrypt(certificate, chunk['path'], destination, openssl)
                manifest['ciphertexts'][cipher_name] = ciphertext_entry(destination)
                parts.append({'name': chunk['name'], 'sha256': chunk['sha256'],
                              'size': chunk['size'], 'ciphertext': cipher_name})
                with open(chunk['path'], 'rb') as stream:
                    for block in iter(lambda: stream.read(1 << 20), b''):
                        stream_sha.update(block)
                        stream_size += len(block)
            manifest['chunks'] = {'prefix': prefix, 'stream_name': args.chunk_stream,
                                  'stream_sha256': stream_sha.hexdigest(),
                                  'stream_size': stream_size, 'count': len(parts),
                                  'parts': parts}
    else:
        cipher_name = 'outputs.tar.gz.cms'
        destination = out / cipher_name
        with tempfile.TemporaryDirectory(prefix='tb375fc-seal-') as temporary:
            temporary = Path(temporary)
            info = temporary / 'build-info.json'
            details = {**identity,
                       'framework_revision': manifest.get('framework_revision'),
                       'meta': manifest['meta'],
                       'files': {name: {'sha256': entry['sha256'], 'size': entry['size']}
                                 for name, entry in sorted(files.items())}}
            info.write_text(json.dumps(details, indent=2) + '\n')
            bundle = temporary / 'outputs.tar.gz'
            with tarfile.open(bundle, 'w:gz') as archive:
                archive.add(info, arcname='build-info.json', recursive=False)
                for logical, entry in sorted(files.items()):
                    archive.add(entry['path'], arcname=logical, recursive=False)
            # tarfile.add stores mtime/uid/gid of the runner file; they are not
            # part of the verification, only the member bytes are hashed.
            encrypt(certificate, bundle, destination, openssl)
        manifest['ciphertexts'][cipher_name] = ciphertext_entry(destination)
        manifest['bundle'] = cipher_name

    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    total = sum(entry['size'] for entry in manifest['ciphertexts'].values())
    print(f'sealed {len(manifest["files"])} file(s) and '
          f'{len((manifest.get("chunks") or {}).get("parts", []))} chunk(s) as '
          f'{len(manifest["ciphertexts"])} ciphertext(s), {total} bytes; '
          f'manifest written to {out / "manifest.json"}')
    print('Sealed for the checked-in recipient certificate; no private key used')
    return 0


if __name__ == '__main__':
    sys.exit(main())
