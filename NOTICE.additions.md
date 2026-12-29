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
| `package/bluetooth/Tb375fcBtTransportStub.c` | BSD-2-Clause-Patent | inert host transport implementation |
| `scripts/build-tb375fc-wireless.py` | BSD-2-Clause-Patent | archive build recipe (defers the ConnSys metaclass constructor, generates weak defaults) |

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

## 4. Not reused (licence boundary)

- `UniXNU/QcaBluetooth` (repository licence GPL-2.0, `src/qbt_transport.c`
  APSL-2.0): not vendored. `package/bluetooth/qbt_transport.h` was written from
  the call sites of the MIT-licensed TB375FC driver and only declares the small
  contract it uses; `Tb375fcBtTransportStub.c` implements it as an inert sink.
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
