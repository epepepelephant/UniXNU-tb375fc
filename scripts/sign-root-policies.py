#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Sign the TB375FC SHNGROOT windows with the local owner key and emit header-only root policies.

The kernel cannot carry the block hash tables (OS alone is 3,538,432 * 32 B = 113.2 MB), so the
policies shipped here are *header-only*: 544 bytes per window (160-byte VerifiedRoot header plus a
384-byte RSA-3072 signature). The matching bare tables are written to a scratch directory and are
meant to be appended to the userdata image as SHNGROOT v2 data objects by
scripts/build-userdata-root-v2.py; the kernel reassembles `544 + table` and calls the unmodified
vr_open(), which re-checks the RSA signature and sha256(table) == header[88:120].

Only small, non-secret files land in the repository:
    <output>/<Window>/manifest.header.bin   544 B
    <output>/<Window>/trusted-key.bin       395 B  (VROOTKEY anchor, public)
    <output>/<Window>/verification.json     the record scripts/unixnu/root_policies.py validates
    <output>/root-policies.bin              1712 B VROOTB01 handoff bundle (3 x 544 B)

The owner private key never leaves the host and is never written to the repository.
"""
import argparse
import ctypes
import hashlib
import importlib.util
import json
import struct
import subprocess
import sys
import tempfile
import tomllib
import uuid
from pathlib import Path

MIB = 1 << 20
HEADER_BYTES = 160
SIGNATURE_BYTES = 384
ENVELOPE_BYTES = HEADER_BYTES + SIGNATURE_BYTES


class LimitedReader:
    """A stream over [offset, offset + size) of an image file, as manifest.make() expects."""

    def __init__(self, handle, offset, size):
        self.handle, self.offset, self.remaining = handle, offset, size
        handle.seek(offset)

    def read(self, count=-1):
        if count is None or count < 0:
            count = self.remaining
        data = self.handle.read(min(count, self.remaining))
        self.remaining -= len(data)
        return data


class View(ctypes.Structure):
    _fields_ = [('hashes', ctypes.c_void_p), ('image_bytes', ctypes.c_uint64),
                ('block_count', ctypes.c_uint64), ('generation', ctypes.c_uint64),
                ('volume_uuid', ctypes.c_uint8 * 16), ('image_sha256', ctypes.c_uint8 * 32)]


def parse_manifest(image):
    """Return (version, count, image_bytes, [(name, offset, size, block_size, flags, sha256)])."""
    with image.open('rb') as handle:
        header = handle.read(4096)
    if len(header) != 4096 or header[:8] != b'SHNGROOT':
        raise SystemExit(f'{image}: not a SHNGROOT image')
    if hashlib.sha256(header[:4064]).digest() != header[4064:4096]:
        raise SystemExit(f'{image}: manifest self-digest mismatch')
    version, count, image_bytes = struct.unpack_from('<IIQ', header, 8)
    if not 1 <= count <= 8:
        raise SystemExit(f'{image}: manifest holds {count} entries')
    entries = []
    for index in range(count):
        name, offset, size, block_size, flags, digest, _ = struct.unpack_from('<32sQQII32s40s', header, 24 + 128 * index)
        entries.append((name.split(b'\0', 1)[0].decode(), offset, size, block_size, flags, digest.hex()))
    return version, count, image_bytes, entries


def load_manifest_module(tree):
    path = tree / 'kits/VerifiedRoot/tools/manifest.py'
    spec = importlib.util.spec_from_file_location('tb_verified_root_manifest', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_host_library(tree, work):
    """Compile the unmodified VerifiedRoot C code with the OpenSSL provider (host-only verifier)."""
    kit = tree / 'kits/VerifiedRoot'
    library = work / 'verified-root-host.so'
    command = ['cc', '-std=c11', '-O2', '-fPIC', '-shared', '-I', str(kit / 'include'),
               str(kit / 'src/verified_root.c'), str(kit / 'tests/openssl_provider.c'),
               '-o', str(library), '-lcrypto']
    subprocess.run(command, check=True)
    return library


def verify_with_host_library(library, envelope, anchor, generation, image, offset, size):
    """Real C authentication of the full envelope plus every 4 KiB block of the original window."""
    native = ctypes.CDLL(str(library))
    native.vr_host_open.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                    ctypes.c_uint64, ctypes.POINTER(View)]
    native.vr_host_block.argtypes = [ctypes.POINTER(View), ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t]
    encoded = ctypes.create_string_buffer(envelope, len(envelope))
    key = ctypes.create_string_buffer(anchor, len(anchor))
    view = View()
    status = native.vr_host_open(encoded, len(envelope), key, generation, ctypes.byref(view))
    if status:
        raise SystemExit(f'C policy authentication failed with status {status}')
    if view.image_bytes != size:
        raise SystemExit('signed image size differs from the window size')
    digest = hashlib.sha256()
    with image.open('rb') as handle:
        reader = LimitedReader(handle, offset, size)
        for index in range(view.block_count):
            want = min(4096, size - index * 4096)
            block = reader.read(want)
            if len(block) != want:
                raise SystemExit(f'short read from {image} at block {index}')
            buffer = ctypes.create_string_buffer(block, len(block))
            if native.vr_host_block(ctypes.byref(view), index, buffer, len(block)) != 0:
                raise SystemExit(f'block {index} failed C verification')
            digest.update(block)
        if reader.remaining:
            raise SystemExit('the window is longer than the signed bounds')
    if digest.digest() != bytes(view.image_sha256):
        raise SystemExit('complete window digest differs from the signed metadata')
    return dict(image_bytes=view.image_bytes, blocks_verified=view.block_count,
                image_sha256=digest.hexdigest(), volume_uuid=str(uuid.UUID(bytes=bytes(view.volume_uuid))).upper(),
                generation=view.generation, trusted_key_sha256=hashlib.sha256(anchor).hexdigest(),
                real_c_signature_and_block_verification=True, original_image_modified=False,
                host_only=True, boot_root_authenticated=False, qemu_tested=False, hardware_tested=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--image', type=Path, required=True, help='SHNGROOT userdata image holding the windows')
    parser.add_argument('--unixnu-tree', type=Path, required=True, help='UniXNU checkout with kits/VerifiedRoot')
    parser.add_argument('--profile', type=Path, required=True, help='profiles/os/<os_profile>/profile.toml')
    parser.add_argument('--private-key', type=Path, required=True, help='owner private key (never committed)')
    parser.add_argument('--public-key', type=Path, required=True, help='package/root-key/owner-public.pem')
    parser.add_argument('--output', type=Path, required=True, help='repository policies directory')
    parser.add_argument('--work', type=Path, required=True, help='scratch directory for the large hash tables')
    parser.add_argument('--generation', type=int, default=1)
    parser.add_argument('--skip-verify', action='store_true', help='skip the host C verification pass')
    args = parser.parse_args()

    for path in (args.image, args.private_key, args.public_key, args.profile):
        if not path.is_file():
            raise SystemExit(f'missing input: {path}')
    if args.work.resolve() == args.output.resolve() or args.output.resolve() in args.work.resolve().parents:
        raise SystemExit('--work must be outside --output: the hash tables must never be committed')
    args.output.mkdir(parents=True, exist_ok=True)
    args.work.mkdir(parents=True, exist_ok=True)

    profile = tomllib.loads(args.profile.read_text())
    order = [window['name'] for window in profile['userdata']['windows']]
    root = profile['root']

    version, count, image_bytes, entries = parse_manifest(args.image)
    windows = {name: (offset, size, flags) for name, offset, size, _, flags, _ in entries}
    missing = [name for name in order if name not in windows]
    if missing:
        raise SystemExit(f'{args.image}: manifest has no window(s) {missing}')
    print(f'{args.image}: SHNGROOT v{version}, {count} entries, {image_bytes} bytes')

    manifest = load_manifest_module(args.unixnu_tree)
    anchor = manifest.public_anchor(args.public_key)
    library = None if args.skip_verify else build_host_library(args.unixnu_tree, args.work)

    headers = []
    for name in order:
        offset, size, flags = windows[name]
        prefix = name.lower()
        expected_uuid = str(uuid.UUID(root[prefix + '_volume_uuid'])).upper()
        expected_digest = root[prefix + '_image_sha256']
        if flags != 1:
            raise SystemExit(f'window {name} is not a read-only block window (flags {flags})')
        work = args.work / name
        with args.image.open('rb') as handle:
            record = manifest.make(LimitedReader(handle, offset, size), size, args.private_key,
                                   args.public_key, uuid.UUID(expected_uuid), args.generation, work)
        if record['image_sha256'] != expected_digest:
            raise SystemExit(f'{name}: window sha256 {record["image_sha256"]} != profile {expected_digest}')
        if record['volume_uuid'] != expected_uuid:
            raise SystemExit(f'{name}: signed volume UUID mismatch')
        envelope = (work / 'manifest.bin').read_bytes()
        header = envelope[:ENVELOPE_BYTES]
        if len(header) != ENVELOPE_BYTES or len(envelope) != ENVELOPE_BYTES + 32 * record['block_count']:
            raise SystemExit(f'{name}: unexpected envelope layout')
        report = (verify_with_host_library(library, envelope, anchor, args.generation, args.image, offset, size)
                  if library else None)
        if report is None:
            raise SystemExit('refusing to write a verification record without a real C verification pass')
        if report['image_sha256'] != expected_digest or report['blocks_verified'] != record['block_count']:
            raise SystemExit(f'{name}: host verification disagrees with the signed record')
        target = args.output / name
        target.mkdir(parents=True, exist_ok=True)
        (target / 'manifest.header.bin').write_bytes(header)
        (target / 'trusted-key.bin').write_bytes((work / 'trusted-key.bin').read_bytes())
        (target / 'verification.json').write_text(json.dumps(report, indent=2) + '\n')
        headers.append(header)
        print(f'{name}: {size} bytes, {record["block_count"]} blocks, sha256 {record["image_sha256"]}, '
              f'table {work / "hashes.bin"} ({32 * record["block_count"]} bytes)')

    total = 32 + 16 * len(headers) + sum(len(header) for header in headers)
    bundle = bytearray(struct.pack('<8sQQQ', b'VROOTB01', 1, len(headers), total))
    cursor = 32 + 16 * len(headers)
    for header in headers:
        bundle += struct.pack('<QQ', cursor, len(header))
        cursor += len(header)
    for header in headers:
        bundle += header
    if len(bundle) != total:
        raise SystemExit('bundle size mismatch')
    (args.output / 'root-policies.bin').write_bytes(bytes(bundle))
    print(f'root-policies.bin: {len(bundle)} bytes, {len(headers)} header-only policies, '
          f'anchor sha256 {hashlib.sha256(anchor).hexdigest()}')


if __name__ == '__main__':
    sys.exit(main())
