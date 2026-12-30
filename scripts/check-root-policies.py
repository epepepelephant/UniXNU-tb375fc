#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-side acceptance check for the TB375FC header-only root policies.

Checks, with the unmodified VerifiedRoot C code compiled against OpenSSL:
  * the 1712-byte VROOTB01 bundle shape the kernel, DarwinBoot and payload.py all validate;
  * every policy in header-only form (vr_open_header), as a complete envelope (vr_open) and on a
    sample of real 4 KiB blocks of the window inside the userdata image;
  * the verification.json record scripts/unixnu/root_policies.py validates at kernel build time;
  * the SHNGROOT v2 manifest: unchanged windows, three flags-3 objects whose bytes equal the
    signed tables, and the exact table LBA the kernel computes from `tbroot_policies=<lba>`.
"""
import argparse
import ctypes
import hashlib
import importlib.util
import json
import random
import struct
import sys
import tomllib
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_signer():
    spec = importlib.util.spec_from_file_location('tb_sign_root_policies', HERE / 'sign-root-policies.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def as_entries(manifest):
    """sign-root-policies.parse_manifest returns tuples; normalise them to dictionaries."""
    return [entry if isinstance(entry, dict) else
            dict(name=entry[0], offset=entry[1], size=entry[2], block_size=entry[3], flags=entry[4],
                 sha256=entry[5]) for entry in manifest]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--policies', type=Path, required=True, help='scripts/policies/<os_profile>')
    parser.add_argument('--work', type=Path, required=True, help='signing scratch directory with manifest.bin')
    parser.add_argument('--unixnu-tree', type=Path, required=True)
    parser.add_argument('--profile', type=Path, required=True)
    parser.add_argument('--image', type=Path, help='SHNGROOT image holding the windows (v1 or v2)')
    parser.add_argument('--v2-image', type=Path, help='SHNGROOT v2 image with the .vroot objects')
    parser.add_argument('--samples', type=int, default=64)
    parser.add_argument('--first-lba', type=int, default=28233728)
    parser.add_argument('--last-lba', type=int, default=62410743)
    parser.add_argument('--persist-first-lba', type=int, default=33311879)
    args = parser.parse_args()

    signer = load_signer()
    profile = tomllib.loads(args.profile.read_text())
    order = [window['name'] for window in profile['userdata']['windows']]
    root = profile['root']
    library = signer.build_host_library(args.unixnu_tree, args.work)
    native = ctypes.CDLL(str(library))
    native.vr_host_open.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                    ctypes.c_uint64, ctypes.POINTER(signer.View)]
    native.vr_host_open_header.argtypes = native.vr_host_open.argtypes
    native.vr_host_block.argtypes = [ctypes.POINTER(signer.View), ctypes.c_uint64, ctypes.c_void_p, ctypes.c_size_t]

    bundle = (args.policies / 'root-policies.bin').read_bytes()
    if bundle[:8] != b'VROOTB01':
        raise SystemExit('bundle magic is not VROOTB01')
    version, count, total = struct.unpack_from('<QQQ', bundle, 8)
    if version != 1 or not 1 <= count <= 16 or total != len(bundle):
        raise SystemExit(f'invalid bundle header: version={version} count={count} total={total} size={len(bundle)}')
    if count != len(order):
        raise SystemExit(f'bundle holds {count} policies, the profile lists {len(order)} windows')
    cursor = 32 + 16 * count
    entries = []
    for index in range(count):
        offset, size = struct.unpack_from('<QQ', bundle, 32 + 16 * index)
        if offset != cursor:
            raise SystemExit(f'bundle entry {index} is not contiguous')
        entries.append((offset, size))
        cursor += size
    if cursor != total:
        raise SystemExit('bundle entries do not fill the handoff')

    anchors = set()
    tables = {}
    keepalive = []
    for name, (offset, size) in zip(order, entries):
        prefix = name.lower()
        expected_uuid = str(uuid.UUID(root[prefix + '_volume_uuid'])).upper()
        expected_digest = root[prefix + '_image_sha256']
        directory = args.policies / name
        record = json.loads((directory / 'verification.json').read_text())
        header = (directory / 'manifest.header.bin').read_bytes()
        anchor = (directory / 'trusted-key.bin').read_bytes()
        anchors.add(anchor)
        if size != 544 or len(header) != 544 or bundle[offset:offset + 544] != header:
            raise SystemExit(f'{name}: the bundle entry is not the committed 544-byte header')
        if len(anchor) != 395 or anchor[:8] != b'VROOTKEY':
            raise SystemExit(f'{name}: trusted-key.bin is not a 395-byte VROOTKEY anchor')
        if (record.get('real_c_signature_and_block_verification') is not True or
                record.get('original_image_modified') is not False or
                record['image_sha256'] != expected_digest or record['volume_uuid'] != expected_uuid or
                record['trusted_key_sha256'] != hashlib.sha256(anchor).hexdigest() or
                record['blocks_verified'] != (record['image_bytes'] + 4095) // 4096 or
                header[56:88].hex() != expected_digest):
            raise SystemExit(f'{name}: verification.json does not match the profile or the signed header')
        generation = record['generation']

        header_buffer = ctypes.create_string_buffer(header, len(header))
        anchor_buffer = ctypes.create_string_buffer(anchor, len(anchor))
        view = signer.View()
        status = native.vr_host_open_header(header_buffer, len(header), anchor_buffer, generation,
                                           ctypes.byref(view))
        if status or str(uuid.UUID(bytes=bytes(view.volume_uuid))).upper() != expected_uuid:
            raise SystemExit(f'{name}: header-only C authentication failed ({status})')
        if view.image_bytes != record['image_bytes'] or view.block_count != record['blocks_verified']:
            raise SystemExit(f'{name}: header-only view disagrees with the record')

        envelope = (args.work / name / 'manifest.bin').read_bytes()
        if envelope[:544] != header or len(envelope) != 544 + 32 * record['blocks_verified']:
            raise SystemExit(f'{name}: work manifest.bin is not the committed header plus its table')
        envelope_buffer = ctypes.create_string_buffer(envelope, len(envelope))
        full = signer.View()
        status = native.vr_host_open(envelope_buffer, len(envelope), anchor_buffer, generation, ctypes.byref(full))
        if status or not full.hashes:
            raise SystemExit(f'{name}: complete-envelope C authentication failed ({status})')
        # vr_view.hashes points into envelope_buffer: keep every buffer alive for the whole run.
        keepalive.append((header_buffer, anchor_buffer, envelope_buffer))
        tables[name] = (record, anchor, full)
        print(f'{name}: header-only + complete envelope accepted by C, {record["blocks_verified"]} blocks, '
              f'sha256 {record["image_sha256"]}')

    if len(anchors) != 1:
        raise SystemExit('the windows do not share one owner anchor')

    if args.image:
        version, count, image_bytes, manifest = signer.parse_manifest(args.image)
        windows = {entry['name']: entry for entry in as_entries(manifest)}
        random.seed(20261229)
        with args.image.open('rb') as handle:
            for name in order:
                record, anchor, full = tables[name]
                entry = windows[name]
                if entry['size'] != record['image_bytes'] or entry['flags'] != 1:
                    raise SystemExit(f'{name}: image window does not match the signed size')
                indices = {0, record['blocks_verified'] - 1}
                indices.update(random.randrange(record['blocks_verified']) for _ in range(args.samples))
                for index in sorted(indices):
                    handle.seek(entry['offset'] + index * 4096)
                    want = min(4096, record['image_bytes'] - index * 4096)
                    block = handle.read(want)
                    buffer = ctypes.create_string_buffer(block, len(block))
                    if native.vr_host_block(ctypes.byref(full), index, buffer, len(block)) != 0:
                        raise SystemExit(f'{name}: block {index} of the real window failed verification')
                print(f'{name}: {len(indices)} real blocks of the image window verified')

    if args.v2_image:
        version, count, image_bytes, manifest = signer.parse_manifest(args.v2_image)
        manifest = as_entries(manifest)
        if version != 2:
            raise SystemExit(f'{args.v2_image}: expected SHNGROOT v2, found version {version}')
        by_name = {entry['name']: entry for entry in manifest}
        manifest_lba = args.first_lba
        for name in order:
            window = by_name.get(name)
            object_entry = by_name.get(name + '.vroot')
            if not window or not object_entry:
                raise SystemExit(f'{name}: v2 manifest lacks the window or its .vroot object')
            if object_entry['flags'] != 3 or object_entry['block_size'] != 4096:
                raise SystemExit(f'{name}: .vroot object must be flags 3 / block 4096')
            record, anchor, full = tables[name]
            table_bytes = 32 * record['blocks_verified']
            if object_entry['size'] != table_bytes:
                raise SystemExit(f'{name}: .vroot object is {object_entry["size"]} bytes, expected {table_bytes}')
            digest = hashlib.sha256()
            with args.v2_image.open('rb') as handle:
                handle.seek(object_entry['offset'])
                remaining = table_bytes
                while remaining:
                    data = handle.read(min(8 << 20, remaining))
                    digest.update(data)
                    remaining -= len(data)
            if digest.hexdigest() != object_entry['sha256']:
                raise SystemExit(f'{name}: .vroot object bytes differ from the manifest digest')
            if digest.hexdigest() != hashlib.sha256((args.work / name / 'hashes.bin').read_bytes()).hexdigest():
                raise SystemExit(f'{name}: .vroot object bytes differ from the signed table')
            lba = args.first_lba + object_entry['offset'] // 4096
            end = lba + (table_bytes + 4095) // 4096
            if lba < args.first_lba or end > args.last_lba + 1:
                raise SystemExit(f'{name}: table LBA {lba}..{end} is outside the macos partition')
            if end > args.persist_first_lba:
                raise SystemExit(f'{name}: table LBA {lba}..{end} overlaps the persist write window')
            print(f'{name}: v2 object {object_entry["name"]} at LBA {lba}..{end - 1} '
                  f'({table_bytes} bytes) matches the signed table')
        print(f'boot argument for the v2 image: tbroot_policies={manifest_lba}')

    print('PASS: TB375FC header-only root policies are consistent')


if __name__ == '__main__':
    sys.exit(main())
