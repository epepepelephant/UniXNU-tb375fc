# NOTICE.additions — 2026-12-29 gap closure (VDEC / key HID / backlight wiring)

This file records the sources, licenses and local modifications added on top of
`NOTICE.md` by the 2026-12-29 gap-closure change (branch `port/gaps`, base `e562554`).
Nothing here is an Apple binary, a vendor firmware blob, or a GPL/AGPL/APSL file.

## New files written for this repository

| File | License | Notes |
|---|---|---|
| `package/keys-hid/Tb375fcKeysHid.cpp` | BSD-2-Clause-Patent | New. Publishes an `IOHIDDevice` for Power / Volume Up / Volume Down with a runtime-adopted 26C5035r vtable and delivers input reports through the original `IOHIDDevice::handleReport`. The vtable adoption sequence, the IOHIDDevice metaclass/C2/vtable addresses and the `IOHIDEventDriver` fallback follow `package/touch-m4/Tb375fcTouchHidMacos.cpp` (same repository, BSD-2-Clause-Patent). Polls no register. |
| `package/keys-hid/Tb375fcKeysHid.h` | BSD-2-Clause-Patent | New. Key-mask ABI shared with the poller in `package/power-m9` (branch `port/audio-power-usb`). |
| `scripts/build-tb375fc-vdec.py` | repository license | New. Compiles `package/mali-m5/Tb375fcVdec.cpp` into `libTb375fcVdec.a`. |
| `scripts/build-tb375fc-backlight.py` | repository license | New. Compiles `package/backlight-m7` into `libTb375fcBacklight.a` (deferred metaclass constructor + probe). |
| `scripts/build-tb375fc-keys.py` | repository license | New. Compiles `package/keys-hid` into `libTb375fcKeys.a`. |

## Files copied from a third-party repository

| File | Source | License |
|---|---|---|
| `package/mali-m5/userspace/mm21_detile.h` | `liimagination/UniXNU-tb375fc` @ `f9488f9`, `drivers/ipados27-nativemali/vdec/mm21_detile.h`, copied byte for byte | MIT (per-file SPDX header retained) |

It is a self-contained ARM64 NEON MediaTek MM21 -> linear NV12 detiler for a future
user-space decoder bridge. It is not compiled by any archive in this repository.

## Local modification of an imported file

`package/mali-m5/Tb375fcVdec.cpp` (MIT, `liimagination/UniXNU-tb375fc` @ `f9488f9`,
already listed in `NOTICE.md`) — `tb375fc_vdec_init_async()` now parses the `vdec`
boot-arg **before** any allocation and defaults to 0 when the boot-arg is absent, so the
driver is inert unless `vdec=1` (M1) or `vdec=2` (M1 + M2 self-test) is passed. The
imported file enabled M1 bring-up by default. With the driver off, the session/allocation
tables and the API lock stay NULL and every `MALI_SEL_VDEC_*` selector returns an error.
No other line of that file was changed.

## Deliberately not copied

`drivers/ipados27-nativemali/vdec/Tb375fcVideoToolbox.mm` (MIT, same upstream commit) is
**not** imported. It installs its hooks by rewriting the GOT of every non-system image and
by inline-patching VideoToolbox functions whose prologues it verifies against the iPadOS
24A446 build, and it reverse-engineers one specific app's decode-callback layout. macOS
27.3 ships a different VideoToolbox, the system-framework path would need code-signing
relaxations, and none of it can be compiled or tested on this host. `docs/port-gaps.md`
records the clean-room plan for a macOS 27 user-space bridge instead.

## Firmware and private data

No firmware is embedded by this change. `Tb375fcVdec.cpp` maps the VCP firmware DRAM
window the bootloader already reserved (`MT6897_VCP_FW_DRAM_PHYS`) and loads no blob;
`package/mali-m5/mali_csffw_embedded.h` stays the existing symbolic placeholder.
