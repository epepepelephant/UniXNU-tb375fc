#!/usr/bin/env python3
"""Turn a raw Android boot.img into a 64 MiB boot_a partition image.

The TB375FC LK finds the boot vbmeta through the AVB footer in the last 64
bytes of boot_a (magic "AVBf").  A raw boot.img written to boot_a loses that
footer (and any stock vbmeta it overwrites), after which LK stops with
"avb_vbmeta_image.c: ... Magic is incorrect" / "g_boot_info.hdr_loaded".

This script keeps the stock (Lenovo 091) vbmeta blob byte-for-byte -- its
self-signature stays valid; its hash descriptor no longer matches the new
image, which an unlocked (orange) bootloader accepts -- moves it to just after
the new boot image (4 KiB aligned), zeros the rest of the partition, and
writes an AVB footer v1.0 that points at it.  This is the method verified on
the same family of device by otti83's avbfooter.py.

The stock vbmeta is Lenovo firmware and must NOT be committed to this public
repository.  Supply it locally from your own official firmware (or, in CI,
from a repository secret; see docs/boota-finalize.md):

  # from the whole stock boot_a partition (e.g. image/boot.img, 64 MiB):
  python3 ci/finalize-boot-a.py \\
      --boot boot.img --stock-partition stock-091-boot.img \\
      --out boot_a-tb375fc.img

  # or from a raw 1664-byte vbmeta blob extracted at the footer offset:
  python3 ci/finalize-boot-a.py \\
      --boot boot.img --vbmeta stock-091-vbmeta.bin \\
      --out boot_a-tb375fc.img

Output checks: 67,108,864 bytes, Android v4 header/kernel fields, the kernel
field (gzip + optional appended DTB, or the LZ4 legacy stream
ci/make-bootimg-stage0.py writes), relocated vbmeta byte-identical to stock,
AVBf fields and AVB0 magic at the footer target.  An optional JSON report
records sizes and SHA-256 digests.

SPDX-License-Identifier: BSD-2-Clause-Patent
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import zlib
from pathlib import Path

PARTITION_SIZE = 64 * 1024 * 1024
FOOTER_SIZE = 64
FOOTER_MAGIC = b'AVBf'
FOOTER_VERSION_MAJOR = 1
FOOTER_VERSION_MINOR = 0
VBMETA_MAGIC = b'AVB0'
VBMETA_HEADER_SIZE = 256
PAGE_SIZE = 4096
BOOT_MAGIC = b'ANDROID!'
DTB_MAGIC = b'\xd0\x0d\xfe\xed'
ALIGNMENT = 4096
# ci/make-bootimg-stage0.py writes an LZ4 legacy kernel field (the format the
# stock 091 kernel uses); the stock image uses 8 MiB blocks.
LZ4_LEGACY_MAGIC = b'\x02\x21\x4c\x18'
LZ4_LEGACY_BLOCK = 8 * 1024 * 1024


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def parse_int(text):
    return int(text, 0)


def parse_vbmeta(blob, label):
    """Validate an AVB vbmeta blob and return (auth_size, aux_size, alg)."""
    if len(blob) < VBMETA_HEADER_SIZE:
        raise SystemExit(f'{label}: {len(blob)} bytes is shorter than the 256-byte vbmeta header')
    if blob[:4] != VBMETA_MAGIC:
        raise SystemExit(f'{label}: no AVB0 magic (found {blob[:4]!r})')
    req_major, req_minor, auth_size, aux_size = struct.unpack_from('>IIQQ', blob, 4)
    alg = struct.unpack_from('>I', blob, 28)[0]
    expected = VBMETA_HEADER_SIZE + auth_size + aux_size
    if len(blob) != expected:
        raise SystemExit(f'{label}: vbmeta size {len(blob)} != 256 + auth {auth_size} + aux {aux_size} = {expected}')
    if req_major != 1:
        raise SystemExit(f'{label}: unsupported vbmeta required version {req_major}.{req_minor}')
    return auth_size, aux_size, alg


def extract_stock_partition(data, path, partition_size):
    """Return (vbmeta_blob, footer64, info) from a whole stock boot_a image."""
    if len(data) != partition_size:
        raise SystemExit(f'{path}: stock partition is {len(data)} bytes, expected {partition_size}')
    footer = data[-FOOTER_SIZE:]
    if footer[:4] != FOOTER_MAGIC:
        raise SystemExit(f'{path}: last 64 bytes are not an AVB footer (magic {footer[:4]!r})')
    major, minor, original_size, vb_off, vb_size = struct.unpack_from('>IIQQQ', footer, 4)
    if major != FOOTER_VERSION_MAJOR:
        raise SystemExit(f'{path}: unsupported AVB footer version {major}.{minor}')
    if vb_off < VBMETA_HEADER_SIZE or vb_off + vb_size > partition_size - FOOTER_SIZE:
        raise SystemExit(f'{path}: footer vbmeta range {vb_off:#x}+{vb_size:#x} is outside the partition')
    blob = data[vb_off:vb_off + vb_size]
    parse_vbmeta(blob, f'{path} vbmeta@{vb_off:#x}')
    info = {
        'stock_footer_version': f'{major}.{minor}',
        'stock_original_image_size': original_size,
        'stock_vbmeta_offset': vb_off,
        'stock_vbmeta_size': vb_size,
    }
    return blob, footer, info


def read_vbmeta_file(path):
    blob = Path(path).read_bytes()
    parse_vbmeta(blob, str(path))
    footer = struct.pack('>4sIIQQQ28x', FOOTER_MAGIC, FOOTER_VERSION_MAJOR,
                         FOOTER_VERSION_MINOR, 0, 0, len(blob))
    info = {'stock_footer_version': f'{FOOTER_VERSION_MAJOR}.{FOOTER_VERSION_MINOR}',
            'stock_original_image_size': None,
            'stock_vbmeta_offset': None,
            'stock_vbmeta_size': len(blob)}
    return blob, footer, info


def check_boot_image(data, path):
    """Validate the Android boot header and the kernel field.

    Two kernel fields are accepted:

      gzip        the ci/make-bootimg-uepl.py output; an appended device tree
                  is validated when present (the stock 091 image has none).
      lz4-legacy  the ci/make-bootimg-stage0.py output (BootShim + FD + UEPL
                  container + Stage 0 + stock Android Image).  Only the frame
                  is walked here - the packer already verified the round trip
                  and the embedded Image's SHA-256.
    """
    if len(data) < PAGE_SIZE:
        raise SystemExit(f'{path}: {len(data)} bytes is smaller than one page')
    if data[:8] != BOOT_MAGIC:
        raise SystemExit(f'{path}: missing ANDROID! boot image magic')
    kernel_size, ramdisk_size, _os_version, header_size = struct.unpack_from('<4I', data, 8)
    header_version = struct.unpack_from('<I', data, 40)[0]
    if header_version not in (3, 4):
        raise SystemExit(f'{path}: Android boot header v{header_version}; this script expects v3/v4')
    if header_size not in (1580, 1584):
        raise SystemExit(f'{path}: unexpected header_size {header_size}')
    if ramdisk_size != 0:
        print(f'warning: {path}: ramdisk_size is {ramdisk_size}; keeping the image as-is', file=sys.stderr)

    kernel_start = PAGE_SIZE
    kernel_end = kernel_start + align_up(kernel_size, PAGE_SIZE)
    if kernel_end > len(data):
        raise SystemExit(f'{path}: kernel field ends at {kernel_end:#x}, past image size {len(data):#x}')
    ramdisk_end = kernel_end + align_up(ramdisk_size, PAGE_SIZE)
    if ramdisk_end > len(data):
        raise SystemExit(f'{path}: ramdisk field ends at {ramdisk_end:#x}, past image size {len(data):#x}')
    signature_size = struct.unpack_from('<I', data, 1580)[0] if header_size >= 1584 else 0
    if header_version == 4 and signature_size > 0:
        sig_end = ramdisk_end + align_up(signature_size, PAGE_SIZE)
        if sig_end > len(data):
            raise SystemExit(f'{path}: v4 signature field ends at {sig_end:#x}, past image size {len(data):#x}')
    kernel = data[kernel_start:kernel_start + kernel_size]
    info = {
        'header_version': header_version,
        'kernel_size': kernel_size,
        'ramdisk_size': ramdisk_size,
        'signature_size': signature_size,
    }

    if kernel[:4] == LZ4_LEGACY_MAGIC:
        offset = 4
        blocks = 0
        while offset + 4 <= len(kernel):
            size = struct.unpack_from('<I', kernel, offset)[0]
            if size == 0 or size > LZ4_LEGACY_BLOCK:
                raise SystemExit(f'{path}: LZ4 legacy block {blocks} has size {size:#x}')
            if offset + 4 + size > len(kernel):
                raise SystemExit(f'{path}: LZ4 legacy block {blocks} runs past the kernel field')
            offset += 4 + size
            blocks += 1
        if blocks < 1:
            raise SystemExit(f'{path}: LZ4 legacy stream contains no blocks')
        if offset != len(kernel):
            raise SystemExit(f'{path}: {len(kernel) - offset} trailing bytes after the LZ4 legacy stream')
        info['kernel_compression'] = 'lz4-legacy'
        info['lz4_blocks'] = blocks
        info['inflated_kernel_bytes'] = None
        info['dtb_bytes'] = 0
        return info

    if len(kernel) < 4 or kernel[:2] != b'\x1f\x8b':
        raise SystemExit(f'{path}: kernel field is neither gzip nor LZ4 legacy')
    unpacker = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        inflated = unpacker.decompress(kernel)
    except zlib.error as exc:
        raise SystemExit(f'{path}: kernel gzip stream is invalid: {exc}') from None
    if not unpacker.eof:
        raise SystemExit(f'{path}: kernel gzip stream is truncated')
    trailing = unpacker.unused_data
    if trailing:
        if len(trailing) < 8 or trailing[:4] != DTB_MAGIC:
            raise SystemExit(f'{path}: bytes after the kernel gzip stream are not a device tree')
        dtb_size = struct.unpack_from('>I', trailing, 4)[0]
        if dtb_size != len(trailing):
            raise SystemExit(f'{path}: DTB header says {dtb_size} bytes, {len(trailing)} appended')
    info['kernel_compression'] = 'gzip'
    info['inflated_kernel_bytes'] = len(inflated)
    info['dtb_bytes'] = len(trailing)
    return info


def build_footer(footer_template, original_size, vb_off, vb_size):
    footer = bytearray(footer_template)
    if len(footer) != FOOTER_SIZE:
        raise SystemExit(f'footer template is {len(footer)} bytes, expected {FOOTER_SIZE}')
    if footer[:4] != FOOTER_MAGIC:
        footer[:4] = FOOTER_MAGIC
    struct.pack_into('>II', footer, 4, FOOTER_VERSION_MAJOR, FOOTER_VERSION_MINOR)
    struct.pack_into('>QQQ', footer, 12, original_size, vb_off, vb_size)
    footer[36:FOOTER_SIZE] = b'\x00' * (FOOTER_SIZE - 36)
    return bytes(footer)


def verify_output(out, boot, vbmeta, partition_size, boot_info):
    if len(out) != partition_size:
        raise SystemExit(f'verify: output is {len(out)} bytes, expected {partition_size}')
    footer = out[-FOOTER_SIZE:]
    if footer[:4] != FOOTER_MAGIC:
        raise SystemExit('verify: AVBf magic missing')
    major, minor, original_size, vb_off, vb_size = struct.unpack_from('>IIQQQ', footer, 4)
    if (major, minor) != (FOOTER_VERSION_MAJOR, FOOTER_VERSION_MINOR):
        raise SystemExit(f'verify: footer version {major}.{minor}')
    if original_size != len(boot):
        raise SystemExit(f'verify: original_image_size {original_size} != boot size {len(boot)}')
    if vb_size != len(vbmeta):
        raise SystemExit(f'verify: vbmeta_size {vb_size} != {len(vbmeta)}')
    if vb_off + vb_size > partition_size - FOOTER_SIZE:
        raise SystemExit('verify: vbmeta overlaps the footer')
    if vb_off < len(boot):
        raise SystemExit('verify: vbmeta overlaps the boot image')
    if out[:len(boot)] != boot:
        raise SystemExit('verify: boot image bytes changed')
    if out[vb_off:vb_off + vb_size] != vbmeta:
        raise SystemExit('verify: relocated vbmeta is not byte-identical to stock')
    if out[vb_off:vb_off + 4] != VBMETA_MAGIC:
        raise SystemExit('verify: no AVB0 magic at footer target')
    if out[:8] != BOOT_MAGIC:
        raise SystemExit('verify: boot magic missing')
    if struct.unpack_from('<I', out, 40)[0] != boot_info['header_version']:
        raise SystemExit('verify: boot header version changed')
    if struct.unpack_from('<I', out, 8)[0] != boot_info['kernel_size']:
        raise SystemExit('verify: kernel_size changed')
    gap = out[len(boot):vb_off]
    if gap.count(0) != len(gap):
        raise SystemExit('verify: unexpected non-zero byte before the vbmeta')
    tail = out[vb_off + vb_size:partition_size - FOOTER_SIZE]
    if tail.count(0) != len(tail):
        raise SystemExit('verify: unexpected non-zero byte after the vbmeta')
    return {
        'footer_version': f'{major}.{minor}',
        'original_image_size': original_size,
        'vbmeta_offset': vb_off,
        'vbmeta_size': vb_size,
    }


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--boot', required=True, type=Path, help='raw Android boot.img from the build')
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--stock-partition', type=Path,
                        help='whole stock boot_a image (64 MiB, e.g. official firmware image/boot.img)')
    source.add_argument('--vbmeta', type=Path,
                        help='raw stock vbmeta blob (1664 bytes on 091/287)')
    parser.add_argument('--out', required=True, type=Path, help='output 64 MiB boot_a image')
    parser.add_argument('--partition-size', type=parse_int, default=PARTITION_SIZE,
                        help=f'boot_a size in bytes (default {PARTITION_SIZE})')
    parser.add_argument('--alignment', type=parse_int, default=ALIGNMENT,
                        help=f'vbmeta alignment in bytes (default {ALIGNMENT})')
    parser.add_argument('--report', type=Path, help='optional JSON report path')
    args = parser.parse_args()

    partition_size = args.partition_size
    if partition_size <= FOOTER_SIZE * 2:
        raise SystemExit(f'--partition-size {partition_size} is too small')
    if args.alignment < PAGE_SIZE or args.alignment & (args.alignment - 1):
        raise SystemExit(f'--alignment must be a power of two >= {PAGE_SIZE}')

    boot = args.boot.read_bytes()
    boot_info = check_boot_image(boot, str(args.boot))
    if args.stock_partition:
        vbmeta, footer_template, stock_info = extract_stock_partition(
            args.stock_partition.read_bytes(), str(args.stock_partition), partition_size)
    else:
        vbmeta, footer_template, stock_info = read_vbmeta_file(args.vbmeta)
    auth_size, aux_size, alg = parse_vbmeta(vbmeta, 'stock vbmeta')

    vb_off = align_up(len(boot), args.alignment)
    if vb_off + len(vbmeta) > partition_size - FOOTER_SIZE:
        raise SystemExit(
            f'boot.img is {len(boot)} bytes ({len(boot) / 1048576:.2f} MiB); with {len(vbmeta)}-byte '
            f'vbmeta at {vb_off:#x} it does not fit a {partition_size}-byte partition '
            f'(limit {partition_size - FOOTER_SIZE - len(vbmeta)} bytes)')

    out = bytearray(partition_size)
    out[:len(boot)] = boot
    out[vb_off:vb_off + len(vbmeta)] = vbmeta
    out[-FOOTER_SIZE:] = build_footer(footer_template, len(boot), vb_off, len(vbmeta))
    out = bytes(out)
    layout = verify_output(out, boot, vbmeta, partition_size, boot_info)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = args.out.with_name(f'{args.out.name}.tmp.{os.getpid()}')
    try:
        tmp_out.write_bytes(out)
        os.replace(tmp_out, args.out)
    except BaseException:
        tmp_out.unlink(missing_ok=True)
        raise

    report = {
        'out': str(args.out),
        'partition_size': partition_size,
        'out_sha256': sha256(out),
        'boot_bytes': len(boot),
        'boot_sha256': sha256(boot),
        'vbmeta_sha256': sha256(vbmeta),
        'vbmeta_algorithm': alg,
        'vbmeta_auth_size': auth_size,
        'vbmeta_aux_size': aux_size,
        'alignment': args.alignment,
        **stock_info,
        **layout,
        'boot_header': boot_info,
    }
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        tmp_report = args.report.with_name(f'{args.report.name}.tmp.{os.getpid()}')
        try:
            tmp_report.write_text(json.dumps(report, indent=2) + '\n')
            os.replace(tmp_report, args.report)
        except BaseException:
            tmp_report.unlink(missing_ok=True)
            raise

    print(f'{args.out}: {partition_size} bytes ({partition_size / 1048576:.0f} MiB), sha256 {report["out_sha256"]}')
    print(f'  boot {len(boot)} bytes ({len(boot):#x}), sha256 {report["boot_sha256"]}')
    print(f'  stock vbmeta {len(vbmeta)} bytes, sha256 {report["vbmeta_sha256"]}, '
          f'relocated to {vb_off:#x} (stock: {stock_info["stock_vbmeta_offset"]})')
    print(f'  AVBf footer v{layout["footer_version"]}: original_image_size={layout["original_image_size"]:#x} '
          f'vbmeta_offset={layout["vbmeta_offset"]:#x} vbmeta_size={layout["vbmeta_size"]:#x}')


if __name__ == '__main__':
    main()
