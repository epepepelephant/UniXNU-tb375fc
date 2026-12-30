# NOTICE additions — MT6897 ConnSys Wi-Fi (soc7_0) and Bluetooth (BGFSYS/BEIF) port

> Status: proposed addition to `NOTICE.md` (kept as a separate file so parallel
> agents can merge it without conflicts). No vendor firmware, Apple binary, MAC
> address, SSID, credential or key is included in any of these files.
## 1. Reused files (per-file SPDX, source repository has no top-level LICENSE)
Source repository: `liimagination/UniXNU-tb375fc`
Commit: `f9488f91b54eb75d7fba26a50196ab9034852e4b` (branch `feat/ipados27-nativemali-120hz`, 2026-12-15)
Local read-only clone used for the copy: `/tmp/unixnu-tb375fc-inspect`
| Our path | Source path | SPDX | Local change |
|---|---|---|---|
| `package/wireless/Tb375fcConnSysABI.h` | `drivers/wireless/Tb375fcConnSysABI.h` | BSD-2-Clause-Patent | none (byte identical, sha256 `3799f90b…fcd`) |
| `package/wireless/Tb375fcWifiEngine.h` | `drivers/wireless/Tb375fcWifiEngine.h` | BSD-2-Clause-Patent | none (byte identical, sha256 `19e18b25…719`) |
| `package/wireless/Tb375fcWifiCrypto.h` | `drivers/wireless/Tb375fcWifiCrypto.h` | BSD-2-Clause-Patent | none (byte identical, sha256 `0df4c37a…285`) |
| `package/wireless/userspace/tb375fc-connsys-ctl.c` | `userspace/wireless/tb375fc-connsys-ctl.c` | BSD-2-Clause-Patent | none (byte identical, sha256 `9e43ccdd…e34`) |
| `package/wireless/Tb375fcConnSys.cpp` | `drivers/wireless/Tb375fcConnSys.cpp` plus two functions and the Stage 1 BT radio mask from `drivers/ipados27-nativemali/mt6897-drivers/wifi-m6/Tb375fcConnSys.cpp` | BSD-2-Clause-Patent | modified, see §3 |
| `package/bluetooth/Tb375fcBluetooth.cpp` | `drivers/ipados27-nativemali/kdriver/Tb375fcBluetooth.cpp` | MIT | modified, see §3 |
The original copyright / licence headers are kept verbatim in every copied file.
BSD-2-Clause-Patent requires the copyright notice, the two conditions, the
disclaimer and the patent grant to survive redistribution in source and binary
form; ship `LICENSE` / `LICENSES/` with any image built from this repository.
## 2. New files written for this repository
| Path | SPDX | Notes |
|---|---|---|
| `package/wireless/Tb375fcWifiEthBridge.cpp` | BSD-2-Clause-Patent | en0 <-> Wi-Fi engine data plane (TX hook, `ifnet_input()` RX, link state) |
| `package/wireless/Tb375fcWifiFirmware.h` | BSD-2-Clause-Patent | firmware placeholder manifest, zero vendor bytes |
| `package/bluetooth/Tb375fcBtFirmware.h` | BSD-2-Clause-Patent | firmware placeholder manifest, zero vendor bytes |
| `package/bluetooth/qbt_transport.h` | BSD-2-Clause-Patent | our own declaration of the host transport contract (see §4) |
| `package/bluetooth/Tb375fcBtTransportStub.c` | BSD-2-Clause-Patent | inert host transport implementation (weak hidden fallback since 2026-12-30) |
| `package/bluetooth/Tb375fcBtTransportSk.c` | BSD-2-Clause-Patent | clean-room UART.SK host transport: kern_control `com.apple.uart.sk.bluetooth`, read-only `kern.qbt_{boot,power_on,firmware}` sysctls, H4 parse + bounded replay, `tb375fc-bt-sk` gated (see §4) |
| `scripts/build-tb375fc-wireless.py` | BSD-2-Clause-Patent | archive build recipe (defers the ConnSys metaclass constructor, generates weak defaults) |
| `scripts/build-tb375fc-bt.py` | BSD-2-Clause-Patent | `build/tb375fc-bt/libTb375fcBt.a` build recipe (compiles Tb375fcBtTransportSk.c, checks the qbt_transport contract symbols are external, invalidates the kernel link stamp) |
## 3. Local modifications to the reused files
`package/wireless/Tb375fcConnSys.cpp`
- UFS read-only transport include changed to our `package/Tb375fcUfsTransport.h`
  (same API); the BUSY retry test now matches our negative errno convention
  (`-(int)TB375FC_UFS_BUSY`).
- `tb375fc-connsys` accepted as the preferred boot-arg name (`connsys` still
  accepted); default remains off.
- Optional shared SPMI-M hooks `tb375fc_spmi_lock()` / `tb375fc_spmi_unlock()`
  (weak import, no-op default) around the PMIF SWINF_2 accesses.
- Bluetooth co-existence exports `tb375fc_connsys_get_bt_windows()` and
  `tb375fc_connsys_notify_bt_power()`, the BT radio mask in Stage 1 and the
  SMC op ids / `OFF_SYSRAM_RADIO_STA` constant they need, ported from the same
  repository's `wifi-m6` variant (BSD-2-Clause-Patent).
- The static constructor is deferred by the build script and invoked explicitly
  from `tb375fc_connsys_init()` between `preModLoad` / `postModLoad`, so the
  archive registers no metaclass when the driver is disabled.
`package/bluetooth/Tb375fcBluetooth.cpp`
- `tb375fc-bt` accepted as the preferred boot-arg name (`bt` still accepted);
  default remains off.
- Uses our own `qbt_transport.h` / `Tb375fcBtTransportStub.c` (see §4) and the
  ConnSys exports from `package/wireless/`.
- 2026-12-30: `beif_boot_cmd()` mirrors its real response bytes into the host
  transport via `qbt_transport_receive()` when verbose mode (`tb375fc-bt=2`)
  is on, so the transport's replay history carries the genuine boot self-test
  event stream (WMT Func ON, HCI_Reset Complete, Read_Local_Version,
  Read_BD_ADDR); in stub mode the sink discards them and boot behaviour is
  unchanged.
## 4. Not reused (licence boundary)
- `UniXNU/QcaBluetooth` (repository licence GPL-2.0, `src/qbt_transport.c`
  APSL-2.0): not vendored. `package/bluetooth/qbt_transport.h` was written from
  the call sites of the MIT-licensed TB375FC driver and only declares the small
  contract it uses; `Tb375fcBtTransportStub.c` implements it as an inert sink.
  Since 2026-12-30 `Tb375fcBtTransportSk.c` implements the same contract
  (strong definitions; the stub keeps weak hidden fallbacks) from only the
  plan fact table (`docs/port-bt-cleanroom.md` §2.2), the MIT driver call
  sites and Apple XNU's own `kern_control` / `sysctl` KPI headers — no byte,
  comment, structure layout or naming of any GPL/APSL file is used, and the
  ABI identifiers (kctl name, sysctl names, channel spec numbers, H4) are
  interoperation facts, not code.
- `liimagination` `drivers/wireless/{NATIVE-CONNSYS-WIFI-BT-PLAN.md,
  build_connsys_driver.py}`, `mt6897-drivers/{bt-m8,wifi-m6}/*.py`,
  `stage4_deferred_metaclass.h`, `scripts/build_desktop_tier3.py`: no SPDX, used
  as facts only (register offsets, sequencing, build integration ideas).
- `otti83/hackiOS-TB375FC-pub` Bluetooth (`Mt6897Bt*.cpp` GPL-2.0-only,
  `HakiosBtTransport.c` APSL-2.0) and `Hakios*` Wi-Fi files (no SPDX): not used.
- `drivers/net/Tb375fcDummyEth.cpp` (MIT) was **not** copied: it subclasses
  `IOEthernetController` and needs IONetworkingFamily headers/link symbols that
  this kernel build does not provide, and a second controller would create a
  second en0. Only its C contract (`tb375fc_eth_register_tx` /
  `tb375fc_eth_rx_deliver` / `tb375fc_eth_set_link`) is implemented, in
  `package/wireless/Tb375fcWifiEthBridge.cpp`, on top of the existing
  `package/macos-eth/Tb375fcEthernet.cpp`.
## 5. Firmware and Apple binaries
- No MediaTek/Lenovo firmware, NVRAM/calibration data, MAC address, SSID or
  credential is committed. `package/wireless/Tb375fcWifiFirmware.h` and
  `package/bluetooth/Tb375fcBtFirmware.h` only name the expected files, their
  runtime directory (`/usr/local/firmware/mt6897`) and the post-build staging
  procedure; the binaries stay in the local `.cache/firmware` and their hashes
  belong in `proprietary-files.txt`.
- `package/wireless/userspace/tb375fc-connsys-ctl.c` is source only; it must be
  compiled and ad-hoc signed on the user's own macOS runner. No Apple binary
  (`bluetoothd`, `BlueTool`, `QcaBTType0.dylib`, `airportd`, …) and no
  re-signed Apple artefact is part of this repository.
# NOTICE additions — audio / power-keys / USB-C host port (2026-12-29)
This file records every source added to this repository by the audio, power/keys and
USB-C host port of 2026-12-29, with its origin, license and local modifications. It
supplements `NOTICE.md`; nothing here changes the terms of any existing file.
## 1. Imported files (per-file permissive SPDX, copied with the original header)
All five files come from one commit of a repository that has **no top-level LICENSE**;
each of them carries its own permissive `SPDX-License-Identifier`, which is the basis
for the reuse (see `docs/license-audit.md` §2.2).
| Local path | Origin | SPDX | sha256 of the imported original |
| `package/audio-m9/Tb375fcAudio.cpp` | `liimagination/UniXNU-tb375fc@f9488f91b54eb75d7fba26a50196ab9034852e4b` `drivers/ipados27-nativemali/kdriver/audio-iso/Tb375fcAudio.cpp` | MIT | `b50da901d3fb87aa39a2d1ea7f11f644cacba79e5a4a2a06b9462bceb43c7b6a` |
| `package/audio-m9/ShengAudioService.cpp` | same commit, `drivers/ipados27-nativemali/mt6897-drivers/audio-m9/ShengAudioService.cpp` | BSD-2-Clause-Patent | `bcb35abbeb24fa47ccd49b77947fd1993856fbd4255f6433817d2fd624030bbe` |
| `package/audio-m9/Tb375fcAudioProbeGlue.cpp` | same commit, `drivers/ipados27-nativemali/mt6897-drivers/audio-m9/Tb375fcAudioProbeGlue.cpp` | MIT | `b6e3658611daa7e6aaf4d1eec3ab309f0019230dff912973aa25a78813cf7132` |
| `package/audio-m9/ref/ShengAudioAbi.h` | same commit, `drivers/ipados27-nativemali/mt6897-drivers/audio-m9/ref/ShengAudioAbi.h` | BSD-2-Clause-Patent | `c78e811c787aeda87dc24d2f45dbc8bb9250cab953bc54acf76d7f2bab682633` |
| `package/audio-m9/hal/ShengAudioPlugIn.c` | same commit, `drivers/ipados27-nativemali/audio-hal/ShengAudioPlugIn.c` | BSD-2-Clause-Patent | `ffbaca00ca772931f9a5f3d5134bc47bf3f76123c4c5d9f55adce029182b1128` |
`ShengAudioService.cpp`, `ref/ShengAudioAbi.h` and `hal/ShengAudioPlugIn.c` are in turn
derived from the UniXNU-sheng `package/ShengAudioService.cpp`, `package/ShengAudioAbi.h`
and `hal/ShengAudioPlugIn.c` (BSD-2-Clause-Patent); the sheng upstream is credited by
the file headers themselves.
Local modifications (all recorded in the file headers and in
`docs/port-audio-power-usb.md`):
* `Tb375fcAudio.cpp` — provenance header; the read-only display/OVL dump
  (`mt6897ProbeDispHwOnce`) is now opt-in via `audio-disp-probe=1` instead of
  `no-disp-probe`; `tb375fc_audio_probe()` logs when it stays disabled; the
  `gTb375fcDisplayOff` declaration changed from `weak` to `weak_import` so the archive
  build generates a hidden weak default (an undefined weak symbol fails the arm64e
  kernel link).
* `ShengAudioService.cpp` — provenance header only. The sandbox grant list was left
  exactly as imported: `NativeSandboxGrantAll = true` already lets any process open the
  user client (XNU patch `patches/xnu-12377/tb375fc-macos-sandbox-grant-all.patch`).
* `hal/ShengAudioPlugIn.c` — provenance header; bundle identifier
  `org.unixnu.tb375fc.audio`, device UID `Tb375fcSpeaker`, model UID
  `Tb375fcSpeakerModel`, device/model name `TB375FC Speakers`; the transport type is a
  build switch (`TB375FC_AUDIO_TRANSPORT`, default built-in); the load log tag is
  `Tb375fcAudio`.
## 2. Files written for this repository (BSD-2-Clause-Patent, "Copyright (c) 2026, TB375FC contributors")
| Path | Note |
|---|---|
| `package/audio-m9/Tb375fcAudioBootstrap.cpp` | `STARTUP` worker that waits for IOResources and calls `tb375fc_audio_probe()`; keeps the audio archive self-contained. |
| `package/audio-m9/hal/Info.plist` | Our own HAL bundle property list for macOS (`CFBundleSupportedPlatforms = MacOSX`); the imported reference `Info.plist` declares `iPhoneOS` and was not copied. |
| `package/audio-m9/aw883xx_fw_slot.h` | Placeholder firmware slot (no vendor bytes) for an optional AW883xx DSP-mode experiment; not included by the driver. |
| `package/usb-host/Tb375fcUsbHost.cpp` | Independent implementation. Register addresses, bit masks and the bring-up order are hardware facts (TB375FC device tree, MT6897/MT6375 register documentation, `docs/design-display-touch.md`). The community file `drivers/usb/Tb375fcUsbHost.cpp` in the same liimagination commit has **no SPDX header** and was read as a fact source only; no code, comment or script from it was copied. |
| `package/power-m9/Tb375fcKeysPolicy.cpp` | Independent implementation of the MT6363 `TOPSTATUS` / MT6897 KPD key poller and the long-press display-blank policy. The register constants match the already-imported MIT file `package/touch-m4/Tb375fcButtonsProbe.cpp` in this repository. |
| `scripts/build-tb375fc-audio.py`, `scripts/build-tb375fc-audio-hal.py`, `scripts/build-tb375fc-usb.py`, `scripts/build-tb375fc-pm.py` | Build scripts written for this repository; they follow the structure of the existing `scripts/build-tb375fc-macos-services.py` and reuse its `weak_import_defaults` / `defer_constructor` helpers from `scripts/build-tb375fc-macos-gop.py`. |
## 3. What was deliberately NOT imported
* `drivers/usb/Tb375fcUsbHost.cpp` and `drivers/usb/README.md` (liimagination) — no SPDX,
  no top-level license: facts only, independent rewrite.
* `drivers/power/Tb375fcPower.cpp` (liimagination) — no SPDX: not used. The battery,
  charger and backlight service already in this repository (`package/macos-power`) is
  unchanged.
* `drivers/ipados27-nativemali/mt6897-drivers/audio-m9/build_m9_audio.py`,
  `build_m9_hal.py`, `ref/Info.plist` — no SPDX: the build scripts were rewritten and the
  property list was written fresh.
* Any Apple binary, IPSW content, kernelcache, or vendor firmware (AW883xx ACF
  containers, Novatek touch firmware, Mali CSF firmware). `package/audio-m9/aw883xx_fw_slot.h`
  is an empty placeholder slot in the same style as `package/mali-m5/mali_csffw_embedded.h`.
## 4. License texts
The imported files are MIT and BSD-2-Clause-Patent. Both texts must accompany any
binary distribution of this repository (source distribution keeps the per-file headers).
No GPL, AGPL or APSL file was introduced.
# NOTICE.additions — 2026-12-29 gap closure (VDEC / key HID / backlight wiring)
This file records the sources, licenses and local modifications added on top of
`NOTICE.md` by the 2026-12-29 gap-closure change (branch `port/gaps`, base `e562554`).
Nothing here is an Apple binary, a vendor firmware blob, or a GPL/AGPL/APSL file.
## New files written for this repository
| File | License | Notes |
| `package/keys-hid/Tb375fcKeysHid.cpp` | BSD-2-Clause-Patent | New. Publishes an `IOHIDDevice` for Power / Volume Up / Volume Down with a runtime-adopted 26C5035r vtable and delivers input reports through the original `IOHIDDevice::handleReport`. The vtable adoption sequence, the IOHIDDevice metaclass/C2/vtable addresses and the `IOHIDEventDriver` fallback follow `package/touch-m4/Tb375fcTouchHidMacos.cpp` (same repository, BSD-2-Clause-Patent). Polls no register. |
| `package/keys-hid/Tb375fcKeysHid.h` | BSD-2-Clause-Patent | New. Key-mask ABI shared with the poller in `package/power-m9` (branch `port/audio-power-usb`). |
| `scripts/build-tb375fc-vdec.py` | repository license | New. Compiles `package/mali-m5/Tb375fcVdec.cpp` into `libTb375fcVdec.a`. |
| `scripts/build-tb375fc-backlight.py` | repository license | New. Compiles `package/backlight-m7` into `libTb375fcBacklight.a` (deferred metaclass constructor + probe). |
| `scripts/build-tb375fc-keys.py` | repository license | New. Compiles `package/keys-hid` into `libTb375fcKeys.a`. |
## Files copied from a third-party repository
| File | Source | License |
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
