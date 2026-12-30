#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pack the Mali NativeAdrenoMetal.bundle of build-gpu-addon.py into a boot payload GPU addon.

The pinned UniXNU framework already delivers such an addon on macOS 27: with boot-arg gpu-addon=1
the kernel writes every addon file whose name starts with GPUBundles/ to the Data volume's
/Library/GPUBundles and protects it with com.apple.rootless = KernelExtensionManagement plus
SF_RESTRICTED, which is what IOGPU's gpu_bundle_find_trusted check asks for
(profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-gpu-bundles.patch).  No union mount over
/System/Library/Extensions is involved, so this repository needs no XNU patch of its own.

What the framework cannot do for a Mali bundle is the packaging step, because
scripts/build-boot-runtime.py builds its own Adreno plugin when the board asks for an addon and
skips the boot shims when an addon is passed in from outside.  This tool does the two steps with
the framework's own scripts, so the result is the same NGPUADD2 container the kernel expects:

  1. scripts/make-gpu-addon.py --publish --no-daemon --prefix GPUBundles --allow-no-shader-cache
     with ADRENO_PLUGIN_DIR pointing at the directory that holds NativeAdrenoMetal.bundle;
  2. optionally the apfs_boot_util boot shim (framework build_boot_shims), which the kernel mounts
     with apfs-boot-shim=1;
  3. the CDHashes of the addon's executables (framework addon_hashes), written as JSON and, with
     --original-trust, appended to an owner trust bundle by scripts/trust-append-module.py.

Nothing here is enabled by the board: [payload.runtime] gpu_addon stays false and no kernel
argument sets gpu-addon=1.  Building the addon is not a hardware test.
"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys


def load_framework(framework: Path):
    """Import the framework's build-boot-runtime.py as a module (its main() is not called)."""
    path = framework / "scripts/build-boot-runtime.py"
    if not path.is_file():
        raise SystemExit(f"framework script missing: {path}")
    spec = importlib.util.spec_from_file_location("unixnu_build_boot_runtime", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def addon_entries(path: Path):
    """(name, mode, size) of every file in an NGPUADD2 addon."""
    data = path.read_bytes()
    if data[:8] != b"NGPUADD2" or struct.unpack_from("<Q", data, 16)[0] != len(data):
        raise SystemExit(f"not an NGPUADD2 addon: {path}")
    entries, at = [], 24
    for _ in range(struct.unpack_from("<I", data, 8)[0]):
        length, mode, size, packed = struct.unpack_from("<IIQQ", data, at)
        at += 24
        name = data[at:at + length - 1].decode()
        at += (length + 7) & ~7
        entries.append((name, mode, size))
        at += (packed + 7) & ~7
    if at != len(data):
        raise SystemExit(f"truncated addon: {path}")
    return entries


def sha256_file(path: Path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--framework", required=True, type=Path, help="UniXNU/UniXNU checkout at the pinned commit")
    parser.add_argument("--plugin-dir", required=True, type=Path,
                        help="directory that holds NativeAdrenoMetal.bundle (the --out of build-gpu-addon.py)")
    parser.add_argument("--out", required=True, type=Path, help="new directory for gpuaddon.bin and its reports")
    parser.add_argument("--work", type=Path, default=None, help="scratch directory (default: <out>/work)")
    parser.add_argument("--pagesize", type=int, default=4096, choices=(4096, 16384), help="boot shim page size")
    parser.add_argument("--with-boot-shims", action="store_true",
                        help="add bootshim/apfs_boot_util (the kernel mounts it with apfs-boot-shim=1)")
    parser.add_argument("--original-trust", type=Path, default=None,
                        help="owner trust bundle (bundle-ipsw-trust.py layout) to append the addon CDHashes to")
    args = parser.parse_args()

    framework = args.framework.resolve()
    plugin_dir = args.plugin_dir.resolve()
    bundle = plugin_dir / "NativeAdrenoMetal.bundle"
    if not (bundle / "Contents/MacOS/NativeAdrenoMetal").is_file():
        raise SystemExit(f"{bundle} is not a macOS NativeAdrenoMetal.bundle (Contents/MacOS/NativeAdrenoMetal missing)")
    out = args.out.resolve()
    work = (args.work or out / "work").resolve()
    out.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True, exist_ok=True)
    runtime = load_framework(framework)

    # 1. The plugin itself, exactly as the framework packs it for macOS 27.
    candidate = work / "gpuaddon.bin"
    if candidate.exists():
        candidate.unlink()
    subprocess.run([sys.executable, str(framework / "scripts/make-gpu-addon.py"), "--publish", "--no-daemon",
                    "--prefix", "GPUBundles", "--allow-no-shader-cache", str(candidate)],
                   check=True, env=dict(os.environ, ADRENO_PLUGIN_DIR=str(plugin_dir)))
    # 2. The boot shim the kernel shows over apfs.fs/Contents/Resources.
    if args.with_boot_shims:
        candidate = runtime.build_boot_shims(work, candidate, pagesize=args.pagesize)
    addon = out / "gpuaddon.bin"
    addon.write_bytes(candidate.read_bytes())

    # 3. The CDHashes the owner trust cache needs for AMFI.
    hashes = runtime.addon_hashes(addon, work / "addon-hashes")
    (out / "owner-trust-cdhashes.json").write_text(json.dumps(sorted(hashes), indent=2) + "\n")
    if args.original_trust:
        trust = out / "owner-trust.bundle"
        subprocess.run([sys.executable, str(framework / "scripts/trust-append-module.py"),
                        str(args.original_trust.resolve()), str(trust), *sorted(hashes)], check=True)

    report = {
        "addon": "gpuaddon.bin",
        "bytes": addon.stat().st_size,
        "sha256": sha256_file(addon),
        "pagesize": args.pagesize,
        "boot_shims": bool(args.with_boot_shims),
        "files": [{"name": name, "mode": f"{mode:o}", "bytes": size} for name, mode, size in addon_entries(addon)],
        "cdhashes": sorted(hashes),
    }
    (out / "gpuaddon.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"{addon}: {report['bytes']} bytes, {len(report['files'])} files, {len(hashes)} CDHash(es)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
