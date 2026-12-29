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

## Checks

```sh
python3 gpu-addon/tools/check-mali-metal.py            # manifest + licence gate
python3 -m py_compile gpu-addon/tools/check-mali-metal.py gpu-addon/tools/build-gpu-addon.py
```

## Build (macOS runner only, never run here)

```sh
python3 gpu-addon/tools/build-gpu-addon.py \
    --upstream <liimagination checkout @ f9488f9> \
    --framework <UniXNU checkout> \
    --mesa-src <Mesa @ 85fda3b3> \
    --work <dir> --out <dir> --platform macos [--vendored gpu-addon]
```

The result is a `NativeAdrenoMetal.bundle` plus `trust.json`; the addon and
owner trust cache still have to be packed and the kernel must be able to write
the bundle to `/Library/GPUBundles` on the Data volume (see
`docs/port-gpu-metal.md`).
