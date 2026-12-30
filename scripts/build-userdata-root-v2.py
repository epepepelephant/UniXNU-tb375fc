#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Turn the SHNGROOT v1 userdata image into a v2 image carrying the bare hash tables.

The three windows stay byte for byte where they are; three flags-3 data objects
(OS.vroot / SystemOS.vroot / App.vroot, block_size 4096) holding only the *bare* block hash
tables (manifest.bin:544, i.e. block_count * 32 bytes) are appended, each 1 MiB aligned, and the
4 KiB manifest block is rewritten as version 2. The kernel reads those objects itself and never
publishes them as block devices.

Nothing is written to the source image and nothing is flashed: this only produces a new file.
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

MIB = 1 << 20
CHUNK = 8 * MIB


def parse_manifest(path):
    with path.open('rb') as handle:
        header = handle.read(4096)
    if len(header) != 4096 or header[:8] != b'SHNGROOT':
        raise SystemExit(f'{path}: not a SHNGROOT image')
    if hashlib.sha256(header[:4064]).digest() != header[4064:4096]:
        raise SystemExit(f'{path}: manifest self-digest mismatch')
    version, count, image_bytes = struct.unpack_from('<IIQ', header, 8)
    entries = []
    for index in range(count):
        name, offset, size, block_size, flags, digest, _ = struct.unpack_from('<32sQQII32s40s', header, 24 + 128 * index)
        entries.append(dict(name=name.split(b'\0', 1)[0].decode(), offset=offset, size=size,
                            block_size=block_size, flags=flags, sha256=digest.hex()))
    return version, count, image_bytes, entries


def align(value):
    return (value + MIB - 1) // MIB * MIB


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--input', type=Path, required=True, help='existing SHNGROOT v1 image (read only)')
    parser.add_argument('--output', type=Path, required=True, help='new SHNGROOT v2 image')
    parser.add_argument('--tables', type=Path, required=True,
                        help='directory with <Window>/hashes.bin (scripts/sign-root-policies.py --work)')
    parser.add_argument('--first-lba', type=int, default=28233728, help='GPT #85 macos first LBA (4 KiB)')
    parser.add_argument('--last-lba', type=int, default=62410743, help='GPT #85 macos last LBA (4 KiB)')
    parser.add_argument('--persist-first-lba', type=int, default=33311879,
                        help='first LBA of the data-persist write window; objects must end before it')
    parser.add_argument('--report', type=Path, help='write a JSON report (default: <output>.json)')
    args = parser.parse_args()

    if args.input.resolve() == args.output.resolve():
        raise SystemExit('refusing to overwrite the source image')
    if args.output.exists():
        raise SystemExit(f'{args.output} already exists; remove it first')
    for path in (args.input,):
        if not path.is_file():
            raise SystemExit(f'missing input: {path}')

    version, count, image_bytes, entries = parse_manifest(args.input)
    if version != 1:
        raise SystemExit(f'{args.input}: expected a SHNGROOT v1 image, found version {version}')
    if any(entry['flags'] != 1 or entry['block_size'] != 512 for entry in entries):
        raise SystemExit(f'{args.input}: v1 images hold read-only 512-byte windows only')
    if args.input.stat().st_size < image_bytes:
        raise SystemExit(f'{args.input}: shorter than its own manifest')

    objects, cursor = [], align(image_bytes)
    for entry in entries:
        table = args.tables / entry['name'] / 'hashes.bin'
        if not table.is_file():
            raise SystemExit(f'missing hash table: {table}')
        size = table.stat().st_size
        if size != (entry['size'] + 4095) // 4096 * 32:
            raise SystemExit(f'{table}: {size} bytes is not block_count * 32 for window {entry["name"]}')
        table_digest = hashlib.sha256()
        with table.open('rb') as handle:
            for data in iter(lambda: handle.read(CHUNK), b''):
                table_digest.update(data)
        objects.append(dict(name=entry['name'] + '.vroot', offset=cursor, size=size,
                            block_size=4096, flags=3, sha256=table_digest.hexdigest(), path=table))
        cursor = align(cursor + size)
    total = cursor
    capacity = (args.last_lba - args.first_lba + 1) * 4096
    if total > capacity:
        raise SystemExit(f'v2 image of {total} bytes exceeds the macos partition ({capacity} bytes)')
    end_lba = args.first_lba + (total + 4095) // 4096
    if end_lba > args.persist_first_lba:
        raise SystemExit(f'v2 image ends at LBA {end_lba}, inside the persist window '
                         f'(first LBA {args.persist_first_lba})')

    header = bytearray(4096)
    header[0:8] = b'SHNGROOT'
    struct.pack_into('<IIQ', header, 8, 2, len(entries) + len(objects), total)
    rows = [(entry, 512, 1) for entry in entries] + [(object, 4096, 3) for object in objects]
    for index, (row, block_size, flags) in enumerate(rows):
        struct.pack_into('<32sQQII32s40s', header, 24 + 128 * index, row['name'].encode(),
                         row['offset'], row['size'], block_size, flags,
                         bytes.fromhex(row['sha256']), bytes(40))
    header[4064:4096] = hashlib.sha256(bytes(header[:4064])).digest()

    args.output.parent.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()

    def emit(target, data):
        target.write(data)
        digest.update(data)

    with args.input.open('rb') as source, args.output.open('wb') as target:
        emit(target, bytes(header))
        source.seek(4096)
        remaining = image_bytes - 4096
        while remaining:
            data = source.read(min(CHUNK, remaining))
            if not data:
                raise SystemExit(f'{args.input}: short read')
            emit(target, data)
            remaining -= len(data)
        position = image_bytes
        for object in objects:
            if object['offset'] < position:
                raise SystemExit('object layout overlaps the windows')
            padding = object['offset'] - position
            while padding:
                step = min(CHUNK, padding)
                emit(target, bytes(step))
                padding -= step
            with object['path'].open('rb') as table:
                while True:
                    data = table.read(CHUNK)
                    if not data:
                        break
                    emit(target, data)
            position = object['offset'] + object['size']
        padding = total - position
        while padding:
            step = min(CHUNK, padding)
            emit(target, bytes(step))
            padding -= step

    if args.output.stat().st_size != total:
        raise SystemExit('output size mismatch')

    report = dict(image_bytes=total, image_sha256=digest.hexdigest(),
                  manifest_sha256=hashlib.sha256(bytes(header)).hexdigest(),
                  first_lba=args.first_lba, last_lba=args.last_lba, end_lba_exclusive=end_lba,
                  windows=[dict(name=e['name'], offset=e['offset'], size=e['size'],
                                lba=args.first_lba + e['offset'] // 4096,
                                blocks=(e['size'] + 4095) // 4096) for e in entries],
                  objects=[dict(name=o['name'], offset=o['offset'], size=o['size'],
                                lba=args.first_lba + o['offset'] // 4096,
                                blocks=(o['size'] + 4095) // 4096, sha256=o['sha256']) for o in objects],
                  capacity_bytes=capacity, hardware_tested=False)
    path = args.report or args.output.with_suffix(args.output.suffix + '.json')
    path.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    sys.exit(main())
