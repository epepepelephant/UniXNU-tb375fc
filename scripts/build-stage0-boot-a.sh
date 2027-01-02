#!/usr/bin/env bash
#
# Build a TB375FC "boot menu" boot_a image (Stage 0 + our UEFI stream + the
# unmodified stock Android Image) from two local inputs:
#
#   --boot   our boot.img          (ci/make-bootimg-uepl.py output, gzip kernel field)
#   --stock  stock 091 boot.img    (whole 64 MiB boot_a from the official firmware)
#   --out    64 MiB boot_a image   (flashable: stock vbmeta relocated + AVBf footer)
#
# Steps (all host side, nothing is written to the repository):
#   1. stage0/build.sh            -> stage0.bin (skipped with --stage0 <bin>)
#   2. ci/make-bootimg-stage0.py  -> boot-stage0.img  (LZ4 legacy kernel field, 4 MiB
#                                    input blocks, code0 = "b stage0", stock Image embedded)
#   3. ci/finalize-boot-a.py      -> <out>            (64 MiB, vbmeta relocated, AVBf footer)
#   4. re-read <out>, print sha256 and the capacity margins (partition side + DRAM side)
#
# The stock boot.img is vendor firmware: it is only read, never copied into the
# repository, and --out / --workdir are refused inside the repository tree.
#
# Environment: STAGE0_PYTHON overrides the interpreter (needs Python >= 3.11 with
# tomllib and python-lz4).  CLANG/LLD/LLVM_* are read by stage0/build.sh.
#
# SPDX-License-Identifier: BSD-2-Clause-Patent

set -euo pipefail

usage() {
  cat <<'EOF'
usage: scripts/build-stage0-boot-a.sh --boot <our boot.img> --stock <stock 091 boot.img>
                                      --out <64 MiB boot_a image> [options]

required:
  --boot <path>          our boot.img (BootShim + UEFI FD + UEPL container, gzip kernel field)
  --stock <path>         stock 091 boot.img (whole 64 MiB partition image)
  --out <path>           output 64 MiB boot_a image (must be outside the repository)

options:
  --label <text>         free text recorded in the summary report and printed (never in the image)
  --flags <n>            Stage 0 flag bits: 1 skip menu, 2 no fastboot entry, 4 decide without
                         drawing (default 0 = full menu, 5 s timeout, default Android)
  --timeout-ms <n>       menu timeout in ms (default 5000)
  --stage0 <path>        reuse an existing stage0.bin instead of running stage0/build.sh
  --summary <path>       also write the summary report (label, sha256, layout, margins) to this path
  --workdir <path>       keep intermediates/reports here (default: mktemp -d; never inside the repo)
  --python <path>        interpreter with tomllib + python-lz4 (default: $STAGE0_PYTHON or autodetect)
  -h, --help             this text
EOF
}

die() { echo "build-stage0-boot-a: $*" >&2; exit 1; }

boot=''; stock=''; out=''; label=''; flags=0; timeout_ms=5000
stage0_bin=''; workdir=''; python_opt=''; summary_path=''

while [ $# -gt 0 ]; do
  case "$1" in
    --boot)       boot=${2:-};       shift 2 ;;
    --stock)      stock=${2:-};      shift 2 ;;
    --out)        out=${2:-};        shift 2 ;;
    --label)      label=${2:-};      shift 2 ;;
    --flags)      flags=${2:-};      shift 2 ;;
    --timeout-ms) timeout_ms=${2:-}; shift 2 ;;
    --stage0)     stage0_bin=${2:-}; shift 2 ;;
    --summary)    summary_path=${2:-}; shift 2 ;;
    --workdir)    workdir=${2:-};    shift 2 ;;
    --python)     python_opt=${2:-}; shift 2 ;;
    -h|--help)    usage; exit 0 ;;
    *)            usage >&2; die "unknown argument: $1" ;;
  esac
done

[ -n "$boot" ]  || { usage >&2; die "--boot is required"; }
[ -n "$stock" ] || { usage >&2; die "--stock is required"; }
[ -n "$out" ]   || { usage >&2; die "--out is required"; }
[[ "$flags" =~ ^[0-9]+$ ]]      || die "--flags must be a non-negative integer"
[[ "$timeout_ms" =~ ^[0-9]+$ ]] || die "--timeout-ms must be a non-negative integer"

[ -f "$boot" ]  || die "our boot.img not found: $boot"
[ -f "$stock" ] || die "stock boot.img not found: $stock"

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
stock_bytes=$(stat -c %s "$stock")
[ "$stock_bytes" -eq 67108864 ] || die "stock boot.img is $stock_bytes bytes; expected the whole 64 MiB boot_a (67108864)"

out_abs=$(realpath -m "$out")
case "$out_abs" in
  "$repo"|"$repo"/*) die "--out is inside the repository ($repo); the image embeds vendor firmware and must stay out of it" ;;
esac
[ "$out_abs" != "$(realpath -m "$boot")" ]  || die "--out must not be the input boot.img"
[ "$out_abs" != "$(realpath -m "$stock")" ] || die "--out must not be the stock boot.img"
mkdir -p "$(dirname "$out_abs")"

# --- interpreter: Python >= 3.11 (tomllib) with python-lz4 -------------------
pick_python() {
  local cand
  for cand in "$python_opt" "${STAGE0_PYTHON:-}" /media/ep/unixnu-build/.venv/bin/python \
              python3.13 python3.12 python3.11 python3; do
    [ -n "$cand" ] || continue
    command -v "$cand" >/dev/null 2>&1 || [ -x "$cand" ] || continue
    if "$cand" -c 'import sys, tomllib, lz4.block; sys.exit(0 if sys.version_info >= (3, 11) else 1)' \
        >/dev/null 2>&1; then
      command -v "$cand" || printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}
py=$(pick_python) || die "no Python >= 3.11 with tomllib and python-lz4 found (set STAGE0_PYTHON or --python)"

# --- work directory (intermediates + reports; never inside the repository) ---
if [ -n "$workdir" ]; then
  workdir=$(realpath -m "$workdir")
  case "$workdir" in
    "$repo"|"$repo"/*) die "--workdir is inside the repository ($repo); intermediates embed vendor firmware" ;;
  esac
  mkdir -p "$workdir"
else
  workdir=$(mktemp -d "${TMPDIR:-/tmp}/tb375fc-stage0-XXXXXX")
fi

echo "== repo      : $repo"
echo "== python    : $py ($("$py" --version 2>&1))"
echo "== our boot  : $boot ($(stat -c %s "$boot") bytes)"
echo "== stock     : $stock ($stock_bytes bytes)"
echo "== out       : $out_abs"
echo "== workdir   : $workdir"
[ -n "$label" ] && echo "== label     : $label"
if [ -n "$summary_path" ]; then
  summary_path=$(realpath -m "$summary_path")
  mkdir -p "$(dirname "$summary_path")"
fi

# --- 1) Stage 0 blob ---------------------------------------------------------
if [ -n "$stage0_bin" ]; then
  [ -f "$stage0_bin" ] || die "stage0.bin not found: $stage0_bin"
  echo "== stage0    : reusing $stage0_bin"
else
  echo "== stage0    : building with stage0/build.sh"
  sh "$repo/stage0/build.sh" "$workdir/stage0"
  stage0_bin="$workdir/stage0/stage0.bin"
fi
[ -s "$stage0_bin" ] || die "stage0 blob is missing or empty: $stage0_bin"

# --- 2) compose: LZ4 legacy kernel field, code0 = b stage0, stock Image embedded
"$py" "$repo/ci/make-bootimg-stage0.py" \
  --device "$repo" \
  --bootimg "$boot" \
  --stock-boot "$stock" \
  --stage0 "$stage0_bin" \
  --out "$workdir/boot-stage0.img" \
  --boot-json "$workdir/boot-stage0.json" \
  --flags "$flags" \
  --timeout-ms "$timeout_ms"

# --- 3) finalize: 64 MiB partition image, stock vbmeta relocated, AVBf footer
# Stage to a temp file in the destination directory and only move to --out
# after read-back verification and the 6 MiB free-tail gate pass.
staged_out=$(mktemp "$(dirname "$out_abs")/.$(basename "$out_abs").stage.XXXXXX")
cleanup_staged() { [ -n "${staged_out:-}" ] && rm -f "$staged_out"; }
trap cleanup_staged EXIT

"$py" "$repo/ci/finalize-boot-a.py" \
  --boot "$workdir/boot-stage0.img" \
  --stock-partition "$stock" \
  --out "$staged_out" \
  --report "$workdir/boot_a-final.json"

# --- 4) re-read the staged output: sha256 + capacity margins -----------------
"$py" - "$staged_out" "$out_abs" "$workdir" "$boot" "$stock" "$label" "$summary_path" <<'PY'
import hashlib, json, sys
from pathlib import Path

staged_out, out, workdir, boot, stock, label = sys.argv[1:7]
summary_path = sys.argv[7]
workdir = Path(workdir)
packed = json.loads((workdir / 'boot-stage0.json').read_text())
final = json.loads((workdir / 'boot_a-final.json').read_text())

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()

mib = 1048576
size = Path(staged_out).stat().st_size
digest = sha256_file(staged_out)
if digest != final['out_sha256']:
    raise SystemExit(f'read-back sha256 {digest} != finalize report {final["out_sha256"]}')
if size != final['partition_size']:
    raise SystemExit(f'read-back size {size} != {final["partition_size"]}')

footer = 64
free_tail = final['partition_size'] - footer - (final['vbmeta_offset'] + final['vbmeta_size'])
inflated = packed['inflated_bytes']
inflated_margin = packed['inflated_limit'] - inflated
if free_tail < 4 * mib:
    print(f'\x1b[31m   MARGIN RED LINE: {free_tail / mib:.2f} MiB < 4 MiB (no-menu finalize floor); menu builds must keep >= 6 MiB\x1b[0m', file=sys.stderr)
if free_tail < 6 * mib:
    print(f'\x1b[31m   MARGIN FAIL: partition margin {free_tail / mib:.2f} MiB < 6 MiB menu threshold (no-menu red line is 4 MiB)\x1b[0m', file=sys.stderr)
    raise SystemExit('partition margin below the 6 MiB menu threshold')

summary = {
    'label': label,
    'out': out,
    'out_bytes': size,
    'out_sha256': digest,
    'inputs': {'our_boot_img': boot, 'our_boot_img_sha256': sha256_file(boot),
               'stock_boot_img': stock, 'stock_boot_img_sha256': sha256_file(stock)},
    'boot_img_bytes': final['boot_bytes'],
    'boot_img_sha256': final['boot_sha256'],
    'kernel_field_bytes': packed['kernel_field_bytes'],
    'kernel_compression': final['boot_header'].get('kernel_compression'),
    'vbmeta_offset': final['vbmeta_offset'],
    'vbmeta_size': final['vbmeta_size'],
    'vbmeta_sha256': final['vbmeta_sha256'],
    'footer_version': final['footer_version'],
    'original_image_size': final['original_image_size'],
    'partition_free_bytes_after_vbmeta': free_tail,
    'inflated_bytes': inflated,
    'inflated_limit': packed['inflated_limit'],
    'inflated_margin_bytes': inflated_margin,
    'layout': packed['layout'],
    'android_image_bytes': packed['android_image_bytes'],
    'android_image_sha256': packed['android_image_sha256'],
    'stage0_flags': packed['stage0_flags'],
    'timeout_ms': packed['timeout_ms'],
    'stage0_meta_crc32': packed['stage0_meta_crc32'],
    'hardware_tested': False,
}
text = json.dumps(summary, indent=2, ensure_ascii=False) + '\n'
(workdir / 'summary.json').write_text(text)
if summary_path:
    Path(summary_path).parent.mkdir(parents=True, exist_ok=True)
    Path(summary_path).write_text(text)

print('== summary')
if label:
    print(f'   label            : {label}')
print(f'   out              : {out}')
print(f'   size             : {size} B ({size / mib:.2f} MiB)')
print(f'   sha256           : {digest}')
print(f'   boot.img         : {final["boot_bytes"]} B ({final["boot_bytes"] / mib:.2f} MiB), '
      f'kernel field {packed["kernel_field_bytes"]} B ({final["boot_header"].get("kernel_compression")})')
print(f'   vbmeta           : {final["vbmeta_size"]} B @ {final["vbmeta_offset"]:#x} '
      f'(sha256 {final["vbmeta_sha256"][:16]}...), AVBf footer v{final["footer_version"]} @ '
      f'{final["partition_size"] - footer:#x}')
print(f'   partition margin : {free_tail} B ({free_tail / mib:.2f} MiB) free after the vbmeta '
      f'(payload container may grow by about that much)')
print(f'   DRAM margin      : inflated {inflated} B ({inflated / mib:.2f} MiB), limit '
      f'{packed["inflated_limit"]:#x} -> {inflated_margin} B ({inflated_margin / mib:.2f} MiB) left')
print(f'   stock Image      : {packed["android_image_bytes"]} B, sha256 {packed["android_image_sha256"]}')
print(f'   stage0           : flags {packed["stage0_flags"]}, timeout {packed["timeout_ms"]} ms, '
      f'meta crc32 {packed["stage0_meta_crc32"]:#010x}')
print(f'   reports          : {workdir}/boot-stage0.json, {workdir}/boot_a-final.json, {workdir}/summary.json')
if summary_path:
    print(f'   summary copy     : {summary_path}')
print('   hardware_tested  : false (host side only)')
PY

mv -f "$staged_out" "$out_abs"
staged_out=''
