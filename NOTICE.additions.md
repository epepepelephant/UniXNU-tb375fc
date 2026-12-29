# NOTICE additions — audio / power-keys / USB-C host port (2026-12-29)

This file records every source added to this repository by the audio, power/keys and
USB-C host port of 2026-12-29, with its origin, license and local modifications. It
supplements `NOTICE.md`; nothing here changes the terms of any existing file.

## 1. Imported files (per-file permissive SPDX, copied with the original header)

All five files come from one commit of a repository that has **no top-level LICENSE**;
each of them carries its own permissive `SPDX-License-Identifier`, which is the basis
for the reuse (see `docs/license-audit.md` §2.2).

| Local path | Origin | SPDX | sha256 of the imported original |
|---|---|---|---|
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
