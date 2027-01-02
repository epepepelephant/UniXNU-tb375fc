#!/usr/bin/env python3
"""Compose a TB375FC boot.img that carries Stage 0, our UEFI stream and the stock Android Image.

Input is the boot.img produced by ci/make-bootimg-uepl.py (BootShim + UEFI FD +
UEPL-LZMA container, gzip kernel field) plus the stock 091 boot.img.  The
output is an Android boot v4 image whose kernel field is an LZ4 legacy stream
(the format the stock 091 kernel uses, and the one djpallax proved LK inflates
up to a 124 MiB image_size) laid out like this once LK inflates it to
kernel_addr 0x40000000:

    0x40000000  BootShim (code0 patched to "b stage0")      0x150
    0x40000150  UEFI FD                                    0x800000
    0x40800150  UEPL-LZMA container                        variable
    ...         Stage 0 (64 KiB slot, metadata patched)     0x10000
    ...         unmodified stock Android Image              ~35.3 MB

Stage 0 chains the embedded Image back to kernel_addr with LK's registers
restored (Android), or enters BootShim at FD_BASE + 0x40 with x1 = FD_BASE +
0x150 (UEFI).  The UEFI side is untouched: the FD, the payload transport and
the memory map keep the addresses they have today.

The stock Image is embedded byte for byte, only re-compressed together with
our stream; its SHA-256 is recorded and re-verified after the round trip.

Nothing from the vendor firmware is written to the repository: the stock
boot.img stays a local input.

Usage:

  python3 ci/make-bootimg-stage0.py --device . \
      --bootimg boot/boot.img \
      --stock-boot /path/to/091/image/boot.img \
      --stage0 stage0/out/stage0.bin \
      --out boot/boot-stage0.img --boot-json boot/boot-stage0.json

SPDX-License-Identifier: BSD-2-Clause-Patent
"""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # Python 3.10
    raise SystemExit('make-bootimg-stage0.py needs Python 3.11+ (tomllib)')

BOOT_MAGIC = b'ANDROID!'
LZ4_LEGACY_MAGIC = b'\x02\x21\x4c\x18'
PAGE = 4096
SHIM_SIZE = 0x150
SHIM_ENTRY_OFF = 0x40          # BootShim _Start, right behind the ARM64 header
SHIM_PAYLOAD_OFF = 0x150       # _Payload == FD source
ARM64_MAGIC_OFF = 56
ARM64_IMAGE_SIZE_OFF = 16
STAGE0_SLOT = 0x10000
STAGE0_META_OFF = 0x400
STAGE0_META_SIZE = 128
STAGE0_META_MAGIC = b'S0META01'
STAGE0_META_CRC_OFF = 12
# LK inflates to kernel_addr; djpallax proved a 124 MiB arena on this LK, and
# 0x47b00000 keeps clear of the BootShim staging page at 0x47b00000.
DEFAULT_MAX_INFLATED = 0x07B00000
# The stock 091 kernel uses 8 MiB legacy blocks.  Our stream contains an
# incompressible region (the LZMA payload container), where LZ4 expands by
# ~0.4 % - an 8 MiB input chunk would produce a block slightly larger than
# 8 MiB, which is exactly the buffer size LK's unlz4 path is built around.
# 4 MiB input chunks keep every compressed block well below that.
LZ4_BLOCK = 4 * 1024 * 1024
LZ4_MAX_COMPRESSED_BLOCK = 8 * 1024 * 1024

FLAG_SKIP_MENU = 1 << 0
FLAG_NO_FASTBOOT = 1 << 1
FLAG_NO_DRAW = 1 << 2


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def lz4_block_decompress(src):
    """Minimal LZ4 block decoder (the legacy frame stores no sizes)."""
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        token = src[i]
        i += 1
        literal = token >> 4
        if literal == 15:
            while True:
                b = src[i]
                i += 1
                literal += b
                if b != 255:
                    break
        out += src[i:i + literal]
        i += literal
        if i >= n:
            break
        offset = src[i] | (src[i + 1] << 8)
        i += 2
        match = token & 15
        if match == 15:
            while True:
                b = src[i]
                i += 1
                match += b
                if b != 255:
                    break
        match += 4
        start = len(out) - offset
        for k in range(match):
            out.append(out[start + k])
    return bytes(out)


def lz4_legacy_decompress(data):
    if data[:4] != LZ4_LEGACY_MAGIC:
        raise SystemExit(f'not an LZ4 legacy stream (magic {data[:4].hex()})')
    i = 4
    out = bytearray()
    while i + 4 <= len(data):
        size = struct.unpack_from('<I', data, i)[0]
        if size == 0 or size > LZ4_MAX_COMPRESSED_BLOCK or i + 4 + size > len(data):
            break
        out += lz4_block_decompress(data[i + 4:i + 4 + size])
        i += 4 + size
    return bytes(out), i


def lz4_legacy_compress(data, level):
    try:
        import lz4.block
    except ModuleNotFoundError:
        raise SystemExit('python-lz4 is required to compress (pip install lz4); '
                         'the decoder in this file is only used for verification')
    out = bytearray(LZ4_LEGACY_MAGIC)
    for i in range(0, len(data), LZ4_BLOCK):
        block = lz4.block.compress(data[i:i + LZ4_BLOCK], mode='high_compression',
                                   compression=level, store_size=False)
        out += struct.pack('<I', len(block)) + block
    return bytes(out)


def parse_boot_image(data, path):
    if data[:8] != BOOT_MAGIC:
        raise SystemExit(f'{path}: no ANDROID! magic')
    kernel_size, ramdisk_size, _os, header_size = struct.unpack_from('<4I', data, 8)
    version = struct.unpack_from('<I', data, 40)[0]
    if version != 4 or header_size != 1584:
        raise SystemExit(f'{path}: header v{version} size {header_size}; expected v4 / 1584')
    start = align_up(header_size, PAGE)
    return kernel_size, ramdisk_size, data[start:start + kernel_size]


def inflate_our_stream(kernel, path):
    if kernel[:2] != b'\x1f\x8b':
        raise SystemExit(f'{path}: kernel field is not gzip (expected the make-bootimg-uepl.py output)')
    unpacker = zlib.decompressobj(16 + zlib.MAX_WBITS)
    stream = unpacker.decompress(kernel)
    if not unpacker.eof:
        raise SystemExit(f'{path}: gzip kernel stream is truncated')
    tail = unpacker.unused_data
    if tail and tail[:4] != b'\xd0\x0d\xfe\xed':
        raise SystemExit(f'{path}: bytes after the gzip stream are not a device tree')
    return stream, tail


def inflate_stock_image(data, path):
    """Return the inflated stock Android Image from a stock boot.img or a raw LZ4 field."""
    if data[:8] == BOOT_MAGIC:
        _kernel_size, _ramdisk, kernel = parse_boot_image(data, path)
    else:
        kernel = data
    if kernel[:4] != LZ4_LEGACY_MAGIC:
        raise SystemExit(f'{path}: kernel field is not LZ4 legacy ({kernel[:4].hex()}); '
                         'this packer expects the stock 091 layout')
    image, consumed = lz4_legacy_decompress(kernel)
    if consumed != len(kernel):
        raise SystemExit(f'{path}: {len(kernel) - consumed} trailing bytes after the LZ4 stream')
    if image[ARM64_MAGIC_OFF:ARM64_MAGIC_OFF + 4] != b'ARMd':
        raise SystemExit(f'{path}: inflated image has no ARM64 magic at offset 56')
    return image


def encode_branch(pc, target):
    delta = target - pc
    if delta % 4 or not -(1 << 27) <= delta < (1 << 27):
        raise SystemExit(f'branch from {pc:#x} to {target:#x} is out of range or misaligned')
    return 0x14000000 | ((delta >> 2) & 0x03FFFFFF)


def patch_meta(slot, fields):
    if slot[STAGE0_META_OFF:STAGE0_META_OFF + 8] != STAGE0_META_MAGIC:
        raise SystemExit('stage0.bin: no metadata magic at 0x400')
    blob = bytearray(slot[STAGE0_META_OFF:STAGE0_META_OFF + STAGE0_META_SIZE])
    struct.pack_into('<QQQQQQIIQIIII', blob, 16,
                     fields['load_base'], fields['shim_entry'], fields['shim_payload'],
                     fields['android_addr'], fields['android_size'], fields['android_image_size'],
                     fields['android_entry_off'], fields['flags'],
                     fields['fb_base'], fields['fb_width'], fields['fb_height'],
                     fields['fb_stride'], fields['timeout_ms'])
    struct.pack_into('<Q', blob, 96, fields['fdt_hint'])
    crc = zlib.crc32(bytes(blob[16:])) & 0xFFFFFFFF
    struct.pack_into('<I', blob, STAGE0_META_CRC_OFF, crc)
    return bytes(blob), crc


def build(args):
    device = Path(args.device).resolve()
    board = tomllib.loads((device / 'board.toml').read_text())
    config = tomllib.loads((device / 'uefi-tb375fc/Resources/Configs' /
                            f"{board['firmware']['config']}.toml").read_text())
    base = int(config['uefi_fd']['base'])
    fd_size = int(config['uefi_fd']['size'])

    our = Path(args.bootimg).read_bytes()
    kernel_size, ramdisk_size, kernel = parse_boot_image(our, args.bootimg)
    if ramdisk_size != 0:
        raise SystemExit(f'{args.bootimg}: ramdisk_size is {ramdisk_size}; the UEFI stream must stay ramdisk-free')
    stream, tail = inflate_our_stream(kernel, args.bootimg)
    if len(stream) < SHIM_SIZE + fd_size:
        raise SystemExit(f'{args.bootimg}: inflated stream is shorter than BootShim + FD')
    if stream[ARM64_MAGIC_OFF:ARM64_MAGIC_OFF + 4] != b'ARMd':
        raise SystemExit(f'{args.bootimg}: BootShim header has no ARM64 magic')
    text_offset, image_size = struct.unpack_from('<QQ', stream, 8)
    if text_offset != base:
        raise SystemExit(f'{args.bootimg}: BootShim text_offset {text_offset:#x} != FD base {base:#x}')

    android = Path(args.android_image).read_bytes() if args.android_image else \
        inflate_stock_image(Path(args.stock_boot).read_bytes(), args.stock_boot)
    if android[ARM64_MAGIC_OFF:ARM64_MAGIC_OFF + 4] != b'ARMd':
        raise SystemExit('stock Android Image has no ARM64 magic at offset 56')
    a_text_offset, a_image_size, a_flags = struct.unpack_from('<QQQ', android, 8)
    if a_text_offset != 0:
        raise SystemExit(f'stock Android Image text_offset is {a_text_offset:#x}; '
                         'Stage 0 chains it to kernel_addr, which needs 0')
    a_code0, a_code1 = struct.unpack_from('<II', android, 0)

    stage0 = Path(args.stage0).read_bytes()
    if len(stage0) > STAGE0_SLOT:
        raise SystemExit(f'{args.stage0}: {len(stage0)} bytes does not fit the 64 KiB slot')

    off_stage0 = align_up(len(stream), PAGE)
    off_android = align_up(off_stage0 + STAGE0_SLOT, PAGE)
    total = off_android + len(android)
    max_inflated = args.max_inflated or DEFAULT_MAX_INFLATED
    if total > max_inflated:
        raise SystemExit(f'inflated stream is {total} bytes ({total / 1048576:.2f} MiB), '
                         f'the limit is {max_inflated:#x}; shrink the payload container')

    android_addr = base + off_android
    stage0_addr = base + off_stage0
    android_image_size = max(a_image_size, len(android))
    android_entry_off = 0
    if (base & 7) != 0 or (android_addr & 7) != 0 or (android_entry_off & 7) != 0:
        raise SystemExit('load_base, android_addr, and android_entry_off must be 8-byte aligned')
    if (base + android_image_size >= (1 << 64) or
            android_addr + len(android) >= (1 << 64) or
            stage0_addr + STAGE0_SLOT >= (1 << 64)):
        raise SystemExit('64-bit address overflow in Stage 0 layout')
    if stage0_addr < base + android_image_size:
        raise SystemExit(
            f'Stage 0 slot ({stage0_addr:#x}) overlaps Android destination window '
            f'({base:#x}..{base + android_image_size:#x})'
        )
    if android_addr < base + android_image_size:
        raise SystemExit('the Android Image overlaps its own destination window')
    if android_addr < stage0_addr + STAGE0_SLOT:
        raise SystemExit('the Android Image overlaps the Stage 0 slot')

    fields = {
        'load_base': base,
        'shim_entry': base + SHIM_ENTRY_OFF,
        'shim_payload': base + SHIM_PAYLOAD_OFF,
        'android_addr': android_addr,
        'android_size': len(android),
        'android_image_size': android_image_size,
        'android_entry_off': android_entry_off,
        'flags': args.flags,
        'fb_base': args.fb_base,
        'fb_width': args.fb_width,
        'fb_height': args.fb_height,
        'fb_stride': args.fb_stride,
        'timeout_ms': args.timeout_ms,
        'fdt_hint': args.fdt_hint,
    }
    meta_blob, meta_crc = patch_meta(stage0, fields)

    composed = bytearray(stream)
    original_code0 = struct.unpack_from('<I', composed, 0)[0]
    composed[0:4] = struct.pack('<I', encode_branch(0, off_stage0))
    composed[ARM64_IMAGE_SIZE_OFF:ARM64_IMAGE_SIZE_OFF + 8] = struct.pack('<Q', total)
    composed += b'\0' * (off_stage0 - len(composed))
    slot = bytearray(stage0) + b'\0' * (STAGE0_SLOT - len(stage0))
    slot[STAGE0_META_OFF:STAGE0_META_OFF + STAGE0_META_SIZE] = meta_blob
    composed += slot
    composed += b'\0' * (off_android - len(composed))
    composed += android
    assert len(composed) == total

    packed = lz4_legacy_compress(bytes(composed), args.lz4_level)
    roundtrip, consumed = lz4_legacy_decompress(packed)
    if consumed != len(packed) or roundtrip != bytes(composed):
        raise SystemExit('LZ4 legacy round trip failed')
    if sha256(roundtrip[off_android:off_android + len(android)]) != sha256(android):
        raise SystemExit('the embedded Android Image changed during compression')

    with tempfile.TemporaryDirectory(prefix='tb375fc-stage0-') as scratch_name:
        scratch = Path(scratch_name)
        kernel_path = scratch / 'Image.lz4'
        kernel_path.write_bytes(packed)
        empty = scratch / 'ramdisk'
        empty.write_bytes(b'')
        candidate = scratch / 'boot.img'
        subprocess.run([sys.executable, str(device / 'uefi-tb375fc/Resources/Scripts/mkbootimg.py'),
                        '--kernel', str(kernel_path), '--ramdisk', str(empty),
                        '--header_version', '4', '--pagesize', str(PAGE),
                        '--base', f'{base:#x}', '--kernel_offset', '0',
                        '--ramdisk_offset', f'{0x26f00000:#x}',
                        '--tags_offset', f'{0x07c80000:#x}',
                        '--cmdline', '', '-o', str(candidate)], check=True)
        data = candidate.read_bytes()

    k_size, r_size, out_kernel = parse_boot_image(data, '<output>')
    if r_size != 0 or out_kernel != packed:
        raise SystemExit('the produced boot image does not carry the composed kernel field')
    if len(data) > 64 * 1024 * 1024:
        raise SystemExit(f'boot.img is {len(data)} bytes; boot_a is 64 MiB')

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)

    report = {
        'plan': 'Stage 0 (LZ4 legacy kernel field: BootShim + FD + UEPL container + Stage 0 + stock Android Image)',
        'layout': {
            'boot_shim': f'0x{base:x} ({SHIM_SIZE} bytes, code0 patched to b stage0)',
            'uefi_fd': f'0x{base + SHIM_SIZE:x} ({fd_size} bytes)',
            'payload_transport_end': f'0x{base + len(stream):x}',
            'stage0': f'0x{stage0_addr:x} ({STAGE0_SLOT} byte slot)',
            'android_image': f'0x{android_addr:x} ({len(android)} bytes)',
            'stream_end': f'0x{base + total:x}',
        },
        'image_bytes': len(data),
        'image_sha256': sha256(data),
        'kernel_field_bytes': len(packed),
        'kernel_field_sha256': sha256(packed),
        'inflated_bytes': total,
        'inflated_limit': max_inflated,
        'android_image_bytes': len(android),
        'android_image_sha256': sha256(android),
        'android_image_size_field': a_image_size,
        'android_flags': a_flags,
        'android_code0': f'0x{a_code0:08x}',
        'android_code1': f'0x{a_code1:08x}',
        'original_code0': f'0x{original_code0:08x}',
        'patched_code0': f'0x{struct.unpack_from("<I", composed, 0)[0]:08x}',
        'stage0_bytes': len(stage0),
        'stage0_meta_crc32': meta_crc,
        'stage0_flags': args.flags,
        'timeout_ms': args.timeout_ms,
        'appended_dtb_bytes': len(tail),
        'appended_dtb_kept': False,
        'lz4_level': args.lz4_level,
        'hardware_tested': False,
    }
    report_path = Path(args.boot_json) if args.boot_json else out.parent / (out.stem + '.json')
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    print(f'== {out}: {len(data)} bytes ({len(data) / 1048576:.2f} MiB), '
          f'kernel field {len(packed)} bytes, inflated {total} bytes ({total / 1048576:.2f} MiB)')
    print(f'== stage0 at 0x{stage0_addr:x}, android image at 0x{android_addr:x} '
          f'(sha256 {report["android_image_sha256"][:16]}...)')
    print(f'== wrote {report_path}')


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--device', required=True, type=Path, help='device repository root')
    parser.add_argument('--bootimg', required=True, type=Path,
                        help='boot.img from ci/make-bootimg-uepl.py (gzip kernel field)')
    parser.add_argument('--stock-boot', type=Path,
                        help='stock 091 boot.img (64 MiB) or its raw LZ4 legacy kernel field')
    parser.add_argument('--android-image', type=Path,
                        help='already inflated stock Android Image (instead of --stock-boot)')
    parser.add_argument('--stage0', required=True, type=Path, help='stage0.bin from stage0/build.sh')
    parser.add_argument('--out', required=True, type=Path, help='output boot.img')
    parser.add_argument('--boot-json', type=Path, help='report path')
    parser.add_argument('--timeout-ms', type=int, default=5000)
    parser.add_argument('--flags', type=int, default=0,
                        help=f'bitmask: {FLAG_SKIP_MENU} skip menu, {FLAG_NO_FASTBOOT} two entries, '
                             f'{FLAG_NO_DRAW} decide without the framebuffer')
    parser.add_argument('--fb-base', type=lambda v: int(v, 0), default=0xFC16F000)
    parser.add_argument('--fb-width', type=int, default=2944)
    parser.add_argument('--fb-height', type=int, default=1840)
    parser.add_argument('--fb-stride', type=int, default=11776)
    parser.add_argument('--fdt-hint', type=lambda v: int(v, 0), default=0x47C80000)
    parser.add_argument('--lz4-level', type=int, default=12)
    parser.add_argument('--max-inflated', type=lambda v: int(v, 0),
                        help=f'inflated stream limit (default {DEFAULT_MAX_INFLATED:#x})')
    args = parser.parse_args()
    if not args.stock_boot and not args.android_image:
        raise SystemExit('pass --stock-boot or --android-image')
    build(args)


if __name__ == '__main__':
    main()
