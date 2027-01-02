#!/usr/bin/env python3
"""Build the TB375FC boot.img with a UEPL-LZMA payload container behind the FD.

Layout of the decompressed kernel stream (LK loads it at 0x40000000):

  0x40000000  BootShim                0x150     (BootShim.S + ARM64 header)
  0x40000150  UEFI FD                 0x800000  ([uefi_fd].size)
  0x40800150  UEPL container          variable  (4 KiB header + LZMA_ALONE stream,
                                                4 KiB aligned; limit below the stack)
  0x45001000  UEFI stack             0x40000   (PcdCPUCoresStackBase)

The container header is the v3 UEPL layout used by otti83's uefipl.h:

  u32 magic "UEPL", u32 flags (1 crc32 | 2 LZMA), u64 size (uncompressed FAT
  bytes), u64 dest (0xC0000000), u8 sha256[32] (FAT), u32 crc32 (FAT),
  u32 data_off (0x1000), u64 compressed_size, u32 compressed_crc32, u32 0

followed at +0x1000 by an LZMA_ALONE stream of the payload FAT volume.
Tb375fcRamDisk decodes it into the 256 MiB window at 0xC0000000, verifies the
CRC-32 and publishes the FAT.  The stream carries LZMA_ALONE's unknown-size
header; the decoder uses the UEPL size field as the destination length.

The result is a header v4 Android boot image with an empty ramdisk slot (LK
does not deliver a vendor ramdisk), verified by unpacking it again.  The whole
image must fit the 64 MiB boot_a partition.

Run after the payload step, e.g.:

  python3 device/ci/make-bootimg-uepl.py --device device \\
    --fd "$RUNNER_TEMP/uefi-fd/SILICIUM_UEFI.fd" \\
    --payload "$WORK_DIR/payload/payload.img" \\
    --dtb "$RUNNER_TEMP/uefi-fd/tb375fc.dtb" \\
    --out "$WORK_DIR/boot/boot.img" --llvm-bin "$(brew --prefix llvm)/bin"

SPDX-License-Identifier: BSD-2-Clause-Patent
"""
import argparse
import gzip
import hashlib
import json
import lzma
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # Python 3.10
    raise SystemExit('make-bootimg-uepl.py needs Python 3.11+ (tomllib)')

UEPL_MAGIC = 0x4C504555            # "UEPL"
UEPL_FLAG_CRC32 = 0x1
UEPL_FLAG_LZMA = 0x2
UEPL_DATA_OFF = 0x1000
UEPL_DEST = 0xC0000000             # Tb375fcRamDisk TB375FC_RAMDISK_BASE
SHIM_SIZE = 0x150                  # BootShim.S + ARM64 image header
PAYLOAD_LABEL = b'TB375FC'
FAT32_LABEL_OFF = 0x47
FAT16_LABEL_OFF = 0x2B
PARTITION_SIZE = 64 * 1024 * 1024  # boot_a
TRANSPORT_END = 0x45001000         # MemoryMapLib TB375FC_PAYLOAD_END / stack
TB375FC_UEPL_MAX_FAT = 0x10000000  # 256 MiB UEPL decode window at 0xC0000000


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def pad(data, alignment):
    return data + b'\0' * (-len(data) % alignment)


def find_tool(name, llvm_bin):
    if llvm_bin:
        candidate = Path(llvm_bin) / name
        if candidate.is_file():
            return str(candidate)
        raise SystemExit(f'--llvm-bin {llvm_bin}: no {name}')
    found = shutil.which(name)
    if found:
        return found
    raise SystemExit(f'{name} not found in PATH; pass --llvm-bin DIR')


def validate_fat(fat):
    if not fat or len(fat) % 512:
        raise SystemExit(f'payload is {len(fat)} bytes: not a whole number of 512-byte sectors')
    if len(fat) > TB375FC_UEPL_MAX_FAT:
        raise SystemExit(f'payload is {len(fat)} bytes ({len(fat) / 1048576:.1f} MiB): '
                         f'exceeds TB375FC_UEPL_MAX_FAT ({TB375FC_UEPL_MAX_FAT:#x} / 256 MiB)')
    if fat[510:512] != b'\x55\xaa':
        raise SystemExit('payload has no FAT boot sector signature (55 AA at 510)')
    if fat[82:87] != b'FAT32':
        raise SystemExit('payload is not FAT32 ("FAT32" at 82 missing)')
    bps = struct.unpack_from('<H', fat, 11)[0]
    total16 = struct.unpack_from('<H', fat, 19)[0]
    total32 = struct.unpack_from('<I', fat, 32)[0]
    total = total32 or total16
    if bps != 512 or total == 0 or total * 512 > len(fat):
        raise SystemExit(f'payload: {bps}-byte sectors, {total} of them, {len(fat)} bytes: invalid FAT32 geometry')
    label = (fat[FAT32_LABEL_OFF:FAT32_LABEL_OFF + 11] if fat[FAT32_LABEL_OFF:FAT32_LABEL_OFF + 11].startswith(PAYLOAD_LABEL)
             else fat[FAT16_LABEL_OFF:FAT16_LABEL_OFF + 11])
    if not label.startswith(PAYLOAD_LABEL):
        raise SystemExit(f'payload FAT label is {label!r}, expected {PAYLOAD_LABEL!r}: Tb375fcRamDisk would not publish it')


def make_container(fat):
    """LZMA-compress the FAT and wrap it in the 4 KiB UEPL v3 header."""
    filters = [{'id': lzma.FILTER_LZMA1, 'preset': 9 | lzma.PRESET_EXTREME, 'lc': 3, 'lp': 0, 'pb': 2}]
    stream = lzma.compress(fat, format=lzma.FORMAT_ALONE, filters=filters)
    if len(stream) < 13 or stream[0] >= 225:
        raise SystemExit('LZMA encoder returned an invalid LZMA_ALONE stream')
    if lzma.decompress(stream, format=lzma.FORMAT_ALONE) != fat:
        raise SystemExit('LZMA round-trip failed')
    head = struct.pack('<IIQQ32sIIQII', UEPL_MAGIC, UEPL_FLAG_CRC32 | UEPL_FLAG_LZMA, len(fat), UEPL_DEST,
                       hashlib.sha256(fat).digest(), crc32(fat), UEPL_DATA_OFF, len(stream),
                       crc32(stream), 0)
    assert len(head) == 80
    return pad(head, UEPL_DATA_OFF) + pad(stream, 0x1000), stream


def build(args):
    device = Path(args.device).resolve()
    board = tomllib.loads((device / 'board.toml').read_text())
    fw = board['firmware']
    config = tomllib.loads((device / 'uefi-tb375fc/Resources/Configs' / f'{fw["config"]}.toml').read_text())
    base = int(config['uefi_fd']['base'])
    fd_size = int(config['uefi_fd']['size'])
    requires_header = config.get('boot_shim', {}).get('requires_kernel_header', True)
    image_cfg = board.get('bootimg', {}).get('image', {})
    header_version = int(image_cfg.get('header_version', 4))
    if header_version != 4:
        raise SystemExit(f'[bootimg.image] header_version is {header_version}; this packer writes header v4')

    max_image = int(args.max_image_bytes or board.get('bootimg', {}).get('max_image_bytes') or PARTITION_SIZE)
    max_image = min(max_image, PARTITION_SIZE)
    container_limit = int(args.container_max_bytes or image_cfg.get('ramdisk_max_bytes') or 0x4800000)
    container_limit = min(container_limit, TRANSPORT_END - (base + SHIM_SIZE + fd_size))

    fd = Path(args.fd).read_bytes()
    if len(fd) != fd_size:
        raise SystemExit(f'FD is {len(fd)} bytes, [uefi_fd].size says {fd_size:#x}')
    fat = Path(args.payload).read_bytes()
    validate_fat(fat)
    dtb = Path(args.dtb).read_bytes()
    if dtb[:4] != b'\xd0\x0d\xfe\xed' or struct.unpack_from('>I', dtb, 4)[0] != len(dtb):
        raise SystemExit(f'{args.dtb}: not a valid compiled device tree')

    print(f'== inputs: FD {len(fd)} B, payload {len(fat)} B ({len(fat) / 1048576:.1f} MiB), dtb {len(dtb)} B', flush=True)
    container, stream = make_container(fat)
    if len(container) > container_limit:
        raise SystemExit(f'UEPL container is {len(container)} bytes ({len(container) / 1048576:.2f} MiB), '
                         f'the transport window allows {container_limit} ({container_limit / 1048576:.2f} MiB); '
                         'the compressed payload must shrink')
    print(f'== LZMA stream {len(stream)} B ({len(stream) / 1048576:.2f} MiB), ratio {len(stream) / len(fat):.3f}, '
          f'container {len(container)} B ({len(container) / 1048576:.2f} MiB)', flush=True)

    with tempfile.TemporaryDirectory(prefix='tb375fc-uepl-') as scratch_name:
        scratch = Path(scratch_name)
        clang = find_tool('clang', args.llvm_bin)
        objcopy = find_tool('llvm-objcopy', args.llvm_bin)
        llvm_nm = find_tool('llvm-nm', args.llvm_bin)
        stream_size = SHIM_SIZE + len(fd) + len(container)
        obj = scratch / 'shim.o'
        shim_bin = scratch / 'shim.bin'
        subprocess.run([clang, '--target=aarch64-none-elf', '-c',
                        f'-DFD_BASE={base:#x}', f'-DFD_SIZE={len(fd):#x}',
                        f'-DREQUIRES_KERNEL_HEADER={int(requires_header)}',
                        f'-DARM64_IMAGE_SIZE={stream_size:#x}',
                        str(device / 'uefi-tb375fc/BootShim/BootShim.S'), '-o', str(obj)], check=True)
        subprocess.run([objcopy, '-O', 'binary', str(obj), str(shim_bin)], check=True)
        shim = shim_bin.read_bytes()
        if len(shim) != SHIM_SIZE:
            raise SystemExit(f'BootShim is {len(shim)} bytes, the layout assumes {SHIM_SIZE}')
        symbols = subprocess.run([llvm_nm, '-n', str(obj)], check=True, capture_output=True, text=True).stdout
        label = next((int(line.split()[0], 16) for line in symbols.splitlines() if line.endswith(' _Payload')), None)
        if label != SHIM_SIZE:
            raise SystemExit(f'_Payload is at {label!r}, not at 0x{SHIM_SIZE:x}')
        if requires_header:
            text_offset, image_size = struct.unpack_from('<QQ', shim, 8)
            if shim[56:60] != b'ARM\x64' or text_offset != base or image_size != stream_size:
                raise SystemExit(f'BootShim header is base {text_offset:#x} size {image_size:#x}, '
                                 f'expected {base:#x}/{stream_size:#x}')

        combined = shim + fd + container
        assert len(combined) == stream_size
        kernel = gzip.compress(combined, mtime=0) + dtb
        kernel_path = scratch / 'Image.gz-dtb'
        kernel_path.write_bytes(kernel)
        empty = scratch / 'ramdisk'
        empty.write_bytes(b'')
        candidate = scratch / 'boot.img'
        subprocess.run([sys.executable, str(device / 'uefi-tb375fc/Resources/Scripts/mkbootimg.py'),
                        '--kernel', str(kernel_path), '--ramdisk', str(empty),
                        '--header_version', '4', '--pagesize', '4096',
                        '--base', f'{base:#x}', '--kernel_offset', '0',
                        '--ramdisk_offset', f'{0x26f00000:#x}', '--tags_offset', f'{0x07c80000:#x}',
                        '--cmdline', '', '-o', str(candidate)], check=True)

        data = candidate.read_bytes()
        if data[:8] != b'ANDROID!':
            raise SystemExit('boot image magic missing')
        version = struct.unpack_from('<I', data, 40)[0]
        kernel_size, ramdisk_size, _, header_size = struct.unpack_from('<4I', data, 8)
        if version != 4 or ramdisk_size != 0 or header_size != 1584:
            raise SystemExit(f'boot image header: v{version}, ramdisk {ramdisk_size}, header_size {header_size}')
        start = 4096 * max(1, -(-header_size // 4096))
        packed = data[start:start + kernel_size]
        unpacker = zlib.decompressobj(16 + zlib.MAX_WBITS)
        inflated = unpacker.decompress(packed)
        if not unpacker.eof or unpacker.unused_data != dtb:
            raise SystemExit('gzip stream and appended device tree do not round-trip')
        if inflated != combined:
            raise SystemExit('decompressed stream is not shim + FD + UEPL container')
        if len(data) > max_image:
            raise SystemExit(f'boot.img is {len(data)} bytes, limit is {max_image} (boot_a is {PARTITION_SIZE})')

        out = Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
        report = {
            'layout': {
                'boot_shim': f'0x{base:x} ({len(shim)} bytes)',
                'uefi_fd': f'0x{base + SHIM_SIZE:x} ({len(fd)} bytes)',
                'uepl_container': f'0x{base + SHIM_SIZE + len(fd):x} ({len(container)} bytes)',
                'stream_end': f'0x{base + stream_size:x}',
                'uepl_dest': f'0x{UEPL_DEST:x}',
                'payload_fat_bytes': len(fat),
                'lzma_stream_bytes': len(stream),
            },
            'image_bytes': len(data),
            'image_sha256': sha256(data),
            'kernel_bytes': len(kernel),
            'kernel_sha256': sha256(kernel),
            'ramdisk_bytes': ramdisk_size,
            'header_version': version,
            'fd_sha256': sha256(fd),
            'dtb_sha256': sha256(dtb),
            'payload_sha256': sha256(fat),
            'payload_bytes': len(fat),
            'container_bytes': len(container),
            'container_sha256': sha256(container),
            'lzma_stream_bytes': len(stream),
            'lzma_crc32': crc32(stream),
            'shim_bytes': len(shim),
            'plan': 'UEPL-LZMA (Plan B transport, 256 MiB window at 0xC0000000)',
            'hardware_tested': False,
        }
        report_path = Path(args.boot_json) if args.boot_json else out.parent / 'boot.json'
        report_path.write_text(json.dumps(report, indent=2) + '\n')
        print(f'== {out}: {len(data)} bytes ({len(data) / 1048576:.2f} MiB, limit {max_image}), sha256 {report["image_sha256"]}')
        print(f'== container at 0x{base + SHIM_SIZE + len(fd):x} -> decoded FAT 0x{UEPL_DEST:x} ({len(fat)} bytes)')
        print(f'== wrote {report_path}')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--device', required=True, type=Path, help='device repository root')
    parser.add_argument('--fd', required=True, type=Path, help='SILICIUM_UEFI.fd (exact [uefi_fd].size)')
    parser.add_argument('--payload', required=True, type=Path, help='payload.img (FAT32 labelled TB375FC)')
    parser.add_argument('--dtb', required=True, type=Path, help='compiled board device tree')
    parser.add_argument('--out', required=True, type=Path, help='output boot.img')
    parser.add_argument('--boot-json', type=Path, help='report path (default: boot.json next to --out)')
    parser.add_argument('--llvm-bin', help='directory with clang, llvm-objcopy and llvm-nm (or LLVM_BIN)')
    parser.add_argument('--max-image-bytes', type=int, help='override [bootimg] max_image_bytes / 64 MiB boot_a')
    parser.add_argument('--container-max-bytes', type=int, help='override [bootimg.image] ramdisk_max_bytes')
    args = parser.parse_args()
    args.llvm_bin = args.llvm_bin or os.environ.get('LLVM_BIN')
    build(args)


if __name__ == '__main__':
    main()
