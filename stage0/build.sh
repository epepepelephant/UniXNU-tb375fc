#!/bin/sh
#
# Build the TB375FC Stage 0 blob on a Linux host.
#
#   stage0/build.sh [outdir]        (default: stage0/out)
#
# Produces outdir/stage0.bin (the blob the packer appends to the kernel
# stream) plus the ELF and the objects, and checks the properties the packer
# and the runtime rely on:
#
#   * no absolute relocations (the blob is moved to an address only the packer
#     knows)
#   * the metadata block sits at STAGE0_META_OFFSET and starts with its magic
#   * the whole slot (image + bss + stack) fits in 64 KiB
#
# Environment: CLANG, LLD, LLVM_OBJCOPY, LLVM_READELF, LLVM_NM, LLVM_OBJDUMP.
#
# SPDX-License-Identifier: BSD-2-Clause-Patent

set -eu

here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}

CLANG=${CLANG:-clang}
LLD=${LLD:-ld.lld}
OBJCOPY=${LLVM_OBJCOPY:-llvm-objcopy}
READELF=${LLVM_READELF:-llvm-readelf}
NM=${LLVM_NM:-llvm-nm}
OBJDUMP=${LLVM_OBJDUMP:-llvm-objdump}

CFLAGS="--target=aarch64-none-elf -ffreestanding -fno-builtin -fno-common -fpie -fvisibility=hidden -fdirect-access-external-data -mgeneral-regs-only -mstrict-align -O2 -Wall -Wextra -I$here"

SOURCES="stage0_meta stage0_lib stage0_plat stage0_keys stage0_fdt stage0_fb stage0_main"

mkdir -p "$out"

for name in $SOURCES; do
  $CLANG $CFLAGS -c "$here/$name.c" -o "$out/$name.o"
done
$CLANG --target=aarch64-none-elf -c "$here/stage0_entry.S" -o "$out/stage0_entry.o"

for obj in "$out"/*.o; do
  if $READELF -r "$obj" | grep -Eq 'R_AARCH64_(ABS|.*GOT)'; then
    echo "stage0: $obj carries an absolute or GOT relocation; the blob would not be position independent" >&2
    $READELF -r "$obj" | grep -E 'R_AARCH64_(ABS|.*GOT)' >&2 || true
    exit 1
  fi
done

$LLD -T "$here/stage0.ld" --no-dynamic-linker -static -o "$out/stage0.elf" "$out"/*.o
$OBJCOPY -O binary "$out/stage0.elf" "$out/stage0.bin"

size=$(wc -c < "$out/stage0.bin")
slot=$($NM "$out/stage0.elf" | awk '/ __stage0_slot_end$/ {print $1}')
echo "stage0: image $size bytes, slot ends at 0x$slot (limit 0x10000)"

if [ $((0x$slot)) -gt 65536 ]; then
  echo "stage0: slot larger than 64 KiB" >&2
  exit 1
fi

magic=$(dd if="$out/stage0.bin" bs=1 skip=1024 count=8 2>/dev/null)
if [ "$magic" != "S0META01" ]; then
  echo "stage0: no metadata magic at 0x400 (found '$magic')" >&2
  exit 1
fi

$OBJDUMP -d "$out/stage0.elf" > "$out/stage0.dis" || true
echo "stage0: wrote $out/stage0.bin"
