#!/usr/bin/env python3
"""Verify and decrypt artifacts sealed by ci/seal-outputs.py (operator machine only).

This script runs on the operator's Linux host with the private key that stays
off GitHub and inside a new output directory; it never flashes or writes a
device partition.

Input directory layout (after `gh run download`):
    manifest.json                  plaintext identity + SHA-256 digests
    outputs.tar.gz.cms             bundle mode (kernel-seed-payload job)
or
    manifest.json
    userdata-root.json.cms         per-file mode (userdata job)
    ud-part-00.cms, ud-part-01.cms, ...   chunks of userdata-root.img.zst

Checks performed before/after decryption:
  * sha256(ci/recipient.pem or --cert) == manifest["certificate_sha256"]
  * manifest identity matches --repo/--commit/--run/--attempt when supplied
    (and manifest["meta"] matches every --expect-meta KEY=VALUE)
  * every ciphertext file exists and matches its manifest SHA-256 and size
  * OpenSSL CMS decryption succeeds (AES-256-GCM / RSA-OAEP-SHA256)
  * every plaintext file matches its manifest SHA-256 and size
  * bundle archives contain only the manifest's regular files (no symlinks,
    duplicates or path traversal) and build-info.json agrees with the manifest
  * chunked streams are concatenated in manifest order and match
    chunks["stream_sha256"] / chunks["stream_size"]

Equivalent manual OpenSSL commands (Linux, OpenSSL 3.x; 1.1.1 cannot decrypt
CMS AES-256-GCM AuthEnvelopedData):

    # 1) bundle (kernel-seed-payload artifact)
    openssl cms -decrypt -binary -inform DER -in outputs.tar.gz.cms \\
      -recip ci/recipient.pem -inkey /path/to/recipient.key \\
      -out outputs.tar.gz
    sha256sum outputs.tar.gz        # compare with manifest["ciphertexts"]
    tar -xzf outputs.tar.gz         # after reviewing the member list
    sha256sum kernel/kernel.macho payload/payload.img runtime/data.dbr

    # 2) per-file userdata artifact
    for f in *.cms; do
      openssl cms -decrypt -binary -inform DER -in "$f" \\
        -recip ci/recipient.pem -inkey /path/to/recipient.key -out "${f%.cms}"
    done
    sha256sum userdata-root.json ud-part-*
    cat ud-part-* > userdata-root.img.zst
    sha256sum userdata-root.img.zst   # == manifest["chunks"]["stream_sha256"]
    zstd -d userdata-root.img.zst -o userdata-root.img
    sha256sum userdata-root.img       # == userdata-root.json["image_sha256"]

Keep the recipient private key (chmod 600) offline and back it up: without it
every sealed artifact is unrecoverable.  After downloading, delete the public
run/artifacts (`gh run delete RUN --repo OWNER/REPO`).
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

MAX_BUNDLE_BYTES = 2 << 30


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def fail(message):
    raise SystemExit(f'unseal: {message}')


def safe_logical(name):
    parts = name.split('/')
    if (not name or name.startswith('/') or any(p in ('', '.', '..') for p in parts)
            or '\\' in name):
        fail(f'unsafe name in manifest/archive: {name!r}')
    return name


def decrypt(openssl, certificate, key, ciphertext, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        [openssl, 'cms', '-decrypt', '-binary', '-inform', 'DER',
         '-in', str(ciphertext), '-recip', str(certificate),
         '-inkey', str(key), '-out', str(destination)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if result.returncode != 0:
        destination.unlink(missing_ok=True)
        fail(f'openssl cms decrypt failed for {ciphertext.name}: '
             f'{result.stderr.strip()[:400]}')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dir', required=True, type=Path,
                        help='directory containing the downloaded manifest and .cms files')
    parser.add_argument('--out', required=True, type=Path,
                        help='new directory for the decrypted, verified outputs')
    parser.add_argument('--key', required=True, type=Path,
                        help='operator private key (recipient.key, never in Git)')
    parser.add_argument('--cert', type=Path,
                        default=Path(__file__).resolve().parent / 'recipient.pem',
                        help='expected recipient certificate (default: ci/recipient.pem)')
    parser.add_argument('--repo', help='expected GITHUB_REPOSITORY (owner/UniXNU-tb375fc)')
    parser.add_argument('--commit', help='expected full GITHUB_SHA of the reviewed run')
    parser.add_argument('--run', help='expected GITHUB_RUN_ID')
    parser.add_argument('--attempt', help='expected GITHUB_RUN_ATTEMPT')
    parser.add_argument('--expect-meta', action='append', default=[], metavar='KEY=VALUE',
                        help='require manifest["meta"][KEY] == VALUE (repeatable)')
    args = parser.parse_args()

    source = args.dir.resolve()
    manifest_path = source / 'manifest.json'
    if not manifest_path.is_file():
        fail(f'manifest.json not found in {source}')
    manifest = json.loads(manifest_path.read_text())

    certificate = args.cert.resolve()
    key = args.key.resolve()
    if not certificate.is_file():
        fail(f'certificate not found: {certificate}')
    if not key.is_file():
        fail(f'private key not found: {key}')
    if sha256(certificate) != manifest.get('certificate_sha256'):
        fail('certificate SHA-256 does not match manifest; wrong recipient/pem?')

    expected_identity = {'GITHUB_REPOSITORY': args.repo, 'GITHUB_SHA': args.commit,
                         'GITHUB_RUN_ID': args.run, 'GITHUB_RUN_ATTEMPT': args.attempt}
    for name, expected in expected_identity.items():
        if expected is not None and manifest.get(name) != expected:
            fail(f'manifest {name}={manifest.get(name)!r} does not match expected {expected!r}')
    for name in ('GITHUB_REPOSITORY', 'GITHUB_SHA', 'GITHUB_RUN_ID', 'GITHUB_RUN_ATTEMPT'):
        if not manifest.get(name):
            fail(f'manifest is missing {name}')
    meta = manifest.get('meta') or {}
    for item in args.expect_meta:
        name, sep, value = item.partition('=')
        if not sep or meta.get(name) != value:
            fail(f'manifest meta {name!r} is {meta.get(name)!r}, expected {value!r}')

    ciphertexts = manifest.get('ciphertexts') or {}
    if not ciphertexts:
        fail('manifest lists no ciphertexts')
    for cipher_name, entry in ciphertexts.items():
        safe_logical(cipher_name)
        path = source / cipher_name
        if not path.is_file():
            fail(f'ciphertext missing: {path}')
        if path.stat().st_size != entry.get('size') or sha256(path) != entry.get('sha256'):
            fail(f'ciphertext SHA-256/size mismatch: {path.name}')

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    openssl = os.environ.get('OPENSSL', 'openssl')
    mode = manifest.get('mode', 'bundle')

    if mode == 'bundle':
        cipher_name = manifest.get('bundle', 'outputs.tar.gz.cms')
        if cipher_name not in ciphertexts:
            fail('bundle ciphertext is not listed in manifest')
        expected_files = manifest.get('files') or {}
        for name in expected_files:
            safe_logical(name)
        with tempfile.TemporaryDirectory(prefix='tb375fc-unseal-') as temporary:
            temporary = Path(temporary)
            bundle = temporary / 'outputs.tar.gz'
            decrypt(openssl, certificate, key, source / cipher_name, bundle)
            total = 0
            seen = set()
            try:
                with tarfile.open(bundle, 'r:gz') as archive:
                    members = archive.getmembers()
                    for member in members:
                        if not member.isfile() or member.issym() or member.islnk():
                            fail(f'archive member is not a regular file: {member.name!r}')
                        if member.name == 'build-info.json':
                            if member.name in seen:
                                fail('duplicate build-info.json in archive')
                            seen.add(member.name)
                            continue
                        logical = safe_logical(member.name)
                        if logical not in expected_files:
                            fail(f'unexpected archive member: {logical!r}')
                        if logical in seen:
                            fail(f'duplicate archive member: {logical!r}')
                        seen.add(logical)
                        total += member.size
                        if total > MAX_BUNDLE_BYTES:
                            fail('bundle exceeds the size limit')
                    missing = set(expected_files) - seen
                    if missing:
                        fail(f'archive is missing files: {sorted(missing)}')
                    for member in members:
                        if member.name == 'build-info.json':
                            info = json.loads(archive.extractfile(member).read().decode('utf-8'))
                            continue
                        destination = out / member.name
                        destination.parent.mkdir(parents=True, exist_ok=True)
                        with archive.extractfile(member) as reader, open(destination, 'wb') as writer:
                            for block in iter(lambda: reader.read(1 << 20), b''):
                                writer.write(block)
                        entry = expected_files[member.name]
                        if (destination.stat().st_size != entry.get('size') or
                                sha256(destination) != entry.get('sha256')):
                            destination.unlink()
                            fail(f'decrypted file digest mismatch: {member.name}')
            except tarfile.TarError as error:
                fail(f'bad bundle archive: {error}')
        if 'info' not in locals():
            fail('archive has no build-info.json')
        for name in ('GITHUB_REPOSITORY', 'GITHUB_SHA', 'GITHUB_RUN_ID', 'GITHUB_RUN_ATTEMPT'):
            if info.get(name) != manifest.get(name):
                fail(f'build-info.json {name} mismatch')
        if info.get('meta') != meta:
            fail('build-info.json meta mismatch')
        recorded = info.get('files') or {}
        if {name: {'sha256': entry.get('sha256'), 'size': entry.get('size')}
                for name, entry in recorded.items()} != expected_files:
            fail('build-info.json file digests mismatch')
        print(f'verified and decrypted {len(expected_files)} file(s) into {out}')
    elif mode == 'per-file':
        for logical, entry in (manifest.get('files') or {}).items():
            safe_logical(logical)
            cipher_name = entry.get('ciphertext') or (logical.replace('/', '__') + '.cms')
            if cipher_name not in ciphertexts:
                fail(f'ciphertext for {logical} is not listed in manifest')
            destination = out / logical
            decrypt(openssl, certificate, key, source / cipher_name, destination)
            if (destination.stat().st_size != entry.get('size') or
                    sha256(destination) != entry.get('sha256')):
                destination.unlink()
                fail(f'decrypted file digest mismatch: {logical}')
        chunks = manifest.get('chunks')
        if chunks:
            parts = chunks.get('parts') or []
            if not parts or len(parts) != chunks.get('count'):
                fail('manifest chunk list is inconsistent')
            stream_name = safe_logical(chunks.get('stream_name', 'userdata-root.img.zst'))
            stream_path = out / stream_name
            digest = hashlib.sha256()
            size = 0
            with tempfile.TemporaryDirectory(prefix='tb375fc-chunks-') as temporary:
                temporary = Path(temporary)
                with open(stream_path, 'wb') as stream:
                    for part in parts:
                        name = safe_logical(part['name'])
                        cipher_name = part.get('ciphertext') or (name + '.cms')
                        if cipher_name not in ciphertexts:
                            fail(f'chunk ciphertext not listed in manifest: {cipher_name}')
                        plain = temporary / name
                        decrypt(openssl, certificate, key, source / cipher_name, plain)
                        if (plain.stat().st_size != part.get('size') or
                                sha256(plain) != part.get('sha256')):
                            fail(f'decrypted chunk digest mismatch: {name}')
                        with open(plain, 'rb') as reader:
                            for block in iter(lambda: reader.read(1 << 20), b''):
                                stream.write(block)
                                digest.update(block)
                                size += len(block)
            if (size != chunks.get('stream_size') or
                    digest.hexdigest() != chunks.get('stream_sha256')):
                stream_path.unlink(missing_ok=True)
                fail('concatenated chunk stream digest mismatch')
            print(f'verified and decrypted {len(parts)} chunk(s) -> {stream_path}')
            print(f'  zstd -d {stream_path} -o {stream_path.with_suffix("")}')
        print(f'verified and decrypted {len(manifest.get("files") or {})} file(s) into {out}')
    else:
        fail(f'unknown manifest mode: {mode!r}')

    print('Build-only outputs: review digests and sizes; this script does not '
          'flash, install or qualify hardware.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
