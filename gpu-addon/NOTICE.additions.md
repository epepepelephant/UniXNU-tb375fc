# gpu-addon/ — provenance, licences and boundaries

This directory holds the Mali-G615 (MT6897) Metal **user-space** sources that a
macOS 27.3 build of this device needs on top of the in-kernel `package/mali-m5`
driver. Nothing here is built by default: `mali` is unset, `[payload.runtime]
gpu_addon = false`, and no `gpu-addon=1` kernel argument is set.

Every file is listed in `SOURCES.sha256` with its SHA-256, byte count, the SPDX
line it carries, its origin class and the upstream path it was copied from.
`tools/check-mali-metal.py` verifies that manifest and refuses GPL/AGPL/APSL
markers, binary blobs and unlisted files.

## 1. Sources

| Source | Revision | Licence of record |
| --- | --- | --- |
| `liimagination/UniXNU-tb375fc`, branch `feat/ipados27-nativemali-120hz` | `f9488f91b54eb75d7fba26a50196ab9034852e4b` | no repository-level LICENSE; per-file `SPDX-License-Identifier` only |
| `UniXNU/NativeMetal` | compared against local checkout `6e484f522ef620d1fa93a58a32f3f27ea054b43e` (`components.toml` pins `677cdbbbf86035ee912ffb716b95d8339c5664fe`) | BSD-2-Clause-Patent, Copyright (c) 2026, UniXNU contributors |
| Mesa genxml `v11.xml` (Collabora Ltd.) | copied from the liimagination tree | MIT, Copyright (C) 2026 Collabora Ltd. |

## 2. Licence matrix of the vendored files

| Class | Files | What the file says | What we rely on |
| --- | --- | --- | --- |
| `native-metal-derived` | 23 | `SPDX-License-Identifier: MIT` | **BSD-2-Clause-Patent** (repository `LICENSE`, UniXNU contributors) for the pre-existing content; the MIT line is kept as the downstream author's statement about their own changes |
| `liimagination-original` | 16 | `SPDX-License-Identifier: MIT` | MIT (`LICENSE-MIT.txt`) |
| `mesa-third-party` | 1 (`panvk-darwin/v11.xml`) | MIT with a Collabora copyright header | MIT |

### 2.1 Why the `native-metal-derived` files are not treated as MIT

Each of those files shares 21 %–100 % of its distinctive lines with a file of
`UniXNU/NativeMetal`, which is BSD-2-Clause-Patent (`SOURCES.sha256` column
`nativemetal-overlap`):

- `air-to-valhall/` is the Mali variant of `cpp/air-to-nir/` (93 %–100 % overlap,
  `valhall_pipeline.cpp` 21 % against `ir3_pipeline.cpp`).
- `schema/include/native_metal/*.h` and `schema/tests/schema_layout_test.cpp` are
  the NativeMetal contracts (82 %–99 %).
- `objc/NativeMaliMetalV2.mm` (83 %) and `objc/NativeMaliMetalV2FFI.h` (97 %) are
  the Mali variant of `objc/NativeAdrenoMetalV2/`.

The clearest case is `rust/metal-plan/examples/emit_layer8a_batch.rs`, which is
not vendored here: the upstream file is BSD-2-Clause-Patent and the copy in the
liimagination tree is byte-identical except that the SPDX line was changed to
MIT. A downstream copy cannot relicense upstream content, so the MIT line on
these files is not a grant we can rely on for the parts that already existed
upstream. BSD-2-Clause-Patent is this repository's own licence, so the files can
still be redistributed here; they must keep the upstream copyright and the
BSD-2-Clause-Patent conditions, and this repository's `LICENSE` and this file
carry them.

**Open item for upstream:** the SPDX lines of the derived files (and the absence
of any copyright line in any of the 40 files) should be raised with
liimagination. Until then the derived files are handled as BSD-2-Clause-Patent
and the original ones as MIT with the attribution of record in
`LICENSE-MIT.txt`.

## 3. Deliberately not vendored

| Path in the liimagination tree | Reason | Alternative |
| --- | --- | --- |
| `rust/metal-plan`, `rust/native-metal-mali-ffi`, `rust/backend-xnu-mali`, `schema/rust`, `Cargo.toml`, `Cargo.lock` | no per-file SPDX. `Cargo.toml` declares `license = "MIT"` for the workspace and `license.workspace = true` in three member manifests, but the repository has no top-level LICENSE and our audit rule only accepts a per-file SPDX or a repository-level licence. `metal-plan` (85 %–100 %), `native-metal-mali-ffi` (76 %) and `schema/rust` (95 %–100 %) are NativeMetal derivatives; `backend-xnu-mali` (4 %–18 %) is mostly original | the builder takes them from the pinned `--upstream` commit `f9488f91b54eb75d7fba26a50196ab9034852e4b` at build time and refuses a checkout at any other commit, so no unlicensed source enters this repository; `sources.json` next to the bundle records the commit actually used and the SHA-256 of `Cargo.toml`, `Cargo.lock` and every crate manifest. **Open item:** the licence status of these crates is still unconfirmed (package-level `MIT` only, no copyright line); they are built, never redistributed by this repository, and the clean alternative is to re-derive them from `UniXNU/NativeMetal` (BSD-2-Clause-Patent) |
| `air-to-valhall/build_*.py`, `csf-mali-v11/build_*.py`, `build_native_mali_bundle.py`, `kdriver/build_nativemali_kernel.py`, `userspace/panvk-darwin/build_panvk_darwin.py`, `userspace/panvk-darwin/mesa-panvk-darwin.patch` | no SPDX | `tools/build-gpu-addon.py` (from sdljwk, BSD-2-Clause-Patent) and our own `tools/check-mali-metal.py`; the Mesa patch stays an external input |
| `userspace/metal-plugin/*`, `userspace/gpu-daemon/*` | the macOS 27 metal2vulkan + PanVK route: `metal2vulkan` is GPL-2.0-or-later OR LGPL-3.0-or-later and must not enter this BSD/MIT chain | not used; the vendored `panvk-darwin/` shim exists only for a Mesa-based kernel validation (off-screen triangle), never for a released bundle |
| `drivers/ipados27-nativemali/appsync-24a446/` | GPL-3.0-or-later / AGPL-3.0-or-later | not used |
| `mali_csffw.bin`, Apple binaries, vendor firmware | proprietary | `proprietary-files.txt`; the kernel slot `package/mali-m5/mali_csffw_embedded.h` stays a placeholder |

## 4. Local modifications

None. All 40 files are byte-identical copies of the upstream paths recorded in
`SOURCES.sha256`. The macOS 27 adaptation of `objc/NativeMaliMetalV2.mm` is not
applied here: `tools/build-gpu-addon.py --platform macos` patches a temporary
copy at build time, so the vendored file stays comparable with upstream.
