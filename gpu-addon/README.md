# gpu-addon/ — Mali-G615 Metal user space (macOS 27.3), vendored and not built by default

What this is: the permissively licensed C/C++/Objective-C++/schema part of the
"pure NativeMetal-on-Mali" user space (`air-to-valhall`, `csf-mali-v11`,
`NativeMaliMetalV2`, the NativeMetal contracts, the VideoToolbox bridge and the
PanVK Darwin shim), pinned by `SOURCES.sha256` and audited in
`NOTICE.additions.md`.

What it is not: a complete or enabled GPU stack.

- The Rust crates (`metal-plan`, `native-metal-mali-ffi`, `backend-xnu-mali`,
  `schema/rust`) are **not** vendored; the builder reads them from a pinned
  `--upstream` checkout.
- Mesa (pinned `85fda3b36405bcaea8bffc64aa4f2651dc90770d`) and its Darwin patch
  are external inputs.
- `metal2vulkan` (GPL-2.0-or-later OR LGPL-3.0-or-later) is not used anywhere.
- No boot argument enables any of this: `mali` is unset, `gpu-addon=1` is not
  set, `board.toml [payload.runtime] gpu_addon = false`.

## Files

| Path | Content |
| --- | --- |
| `SOURCES.sha256` | path, sha256, bytes, SPDX, origin class, upstream path, NativeMetal counterpart and overlap |
| `NOTICE.additions.md` | sources, licence matrix, why the derived files are BSD-2-Clause-Patent, what is deliberately absent |
| `LICENSE-MIT.txt` | MIT text for the files that declare MIT |
| `air-to-valhall/` | AIR/metallib → Mesa NIR → Valhall v11 |
| `csf-mali-v11/` | Mali CSF v11 command stream and descriptor emitter |
| `objc/` | `NativeMaliMetalV2.mm` Metal plugin, its FFI header, iPadOS tunings, descriptor compat header |
| `schema/` | NativeMetal contract headers and their host layout test |
| `vdec/` | user-space VideoToolbox bridge and MM21 detiler for the in-kernel VDEC |
| `panvk-darwin/` | Darwin libdrm/Panthor shim, minimal `xf86drm.h`, Mesa `v11.xml` (kernel-validation route only) |
| `tools/check-mali-metal.py` | verifies the manifest, the licence lines and the absence of blobs and GPL/AGPL/APSL markers |
| `tools/build-gpu-addon.py` | macOS bundle builder (from sdljwk, BSD-2-Clause-Patent); needs macOS, Xcode, Mesa and a pinned `--upstream` checkout |
| `tools/make-mali-gpu-addon.py` | packs the built bundle into the boot payload's `NGPUADD2` GPU addon with the framework's own `make-gpu-addon.py`, `build_boot_shims` and `addon_hashes` |

## Checks

```sh
python3 gpu-addon/tools/check-mali-metal.py            # manifest + licence gate
python3 -m py_compile gpu-addon/tools/check-mali-metal.py gpu-addon/tools/build-gpu-addon.py gpu-addon/tools/make-mali-gpu-addon.py
```

## Build (macOS runner only, never run here)

```sh
python3 gpu-addon/tools/build-gpu-addon.py \
    --upstream liimagination/UniXNU-tb375fc@f9488f91b54eb75d7fba26a50196ab9034852e4b \
    --framework <UniXNU checkout> --framework-sha <ci/framework-revision> \
    --mesa-src https://gitlab.freedesktop.org/mesa/mesa.git@85fda3b36405bcaea8bffc64aa4f2651dc90770d \
    --work <dir> --out <dir> --platform macos [--vendored gpu-addon]
python3 gpu-addon/tools/make-mali-gpu-addon.py \
    --framework <UniXNU checkout> --plugin-dir <out> --out <dir> --with-boot-shims
```

`--upstream` and `--mesa-src` take a checkout path or `REPO@<40-hex sha>`; a
checkout given by path has to be at the pinned commit, and a `REPO@sha` is
fetched into `--work` and verified against its own HEAD. The commits actually
used and the digests of the Rust crate manifests are written to `sources.json`.

The result is a `NativeAdrenoMetal.bundle`, `trust.json`, `sources.json` and a
`gpuaddon.bin` whose entries are `GPUBundles/NativeAdrenoMetal.bundle/...` plus
`bootshim/apfs_boot_util`. The pinned framework revision delivers that addon on
macOS 27 without a patch of ours: with `gpu-addon=1` the kernel writes every
`GPUBundles/` file to the Data volume's `/Library/GPUBundles` and protects it
with `com.apple.rootless = KernelExtensionManagement` and `SF_RESTRICTED`, which
is what IOGPU's trusted-bundle check asks for
(`profiles/os/macos-27.3-26C5035r/patches/xnu-12377/macos-gpu-bundles.patch`);
no union mount over `/System/Library/Extensions` is involved. Enabling it stays
a deliberate operator step: the board keeps `gpu_addon = false` and sets no
`gpu-addon=1`.

## CI

`.github/workflows/macos27.yml` has an optional `gpu-addon` job (`workflow_dispatch`,
`job=gpu-addon`, `macos-26`, no `needs:`, not part of `job=all`, no repository
secret) that runs `check-mali-metal.py`, builds the bundle from the pinned
upstream/Mesa commits, packs the addon and seals everything with
`ci/seal-outputs.py` as `tb375fc-macos27-gpu-addon-<run>-<attempt>`.
