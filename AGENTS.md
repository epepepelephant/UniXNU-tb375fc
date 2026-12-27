# Device agent guide

This repository owns the board DTS, peripheral wiring, component selections,
firmware inputs, partition layout, and packaging for the **Lenovo TB375FC**
(Xiaoxin Pad Pro 12.7 2025, `ro.product.device=TB375FC`, `ro.product.board=P98300DA2`).

## Board facts

- SoC: MediaTek MT6897 / MT8792 (Dimensity 8300 family), 4x Cortex-A510 r1p1 +
  4x Cortex-A715 r1p0, GICv3, 13 MHz architected timer, PSCI 1.0 over SMC.
- RAM / storage: 8 GiB LPDDR (`ro.boot.ddr_size=8589934592`) and 256 GiB UFS
  4.0 (`UFSHCI 0x112b0000`, PHY `0x112a0000`, LUN2 user area, 4 KiB blocks).
- Display: 2944x1840 (native portrait 1840x2944) dual-DSI VDO, 120 Hz panel;
  Novatek NT36532 touch on SPI2 `0x11012000`; Lenovo Tab Pen Plus.
- GPU: Mali-G615 MC5 (CSF MCU v2.5), MMIO `0x13000000`, GPUEB `0x13c00000`.
- Wireless: Wi-Fi-only SKU (`ro.odm.lenovo.tablet=wifi`, `ro.boot.version=WiFi`),
  MediaTek ConnSys soc7_0 + MT6637; no cellular modem is fitted.
- Audio: MediaTek ADSP / AFE `0x11050000`, 4x AW883xx SmartPA on I2C6.
- Power: MT6363/MT6368/MT6685 PMICs, MT6375 charger (I2C5 `0x11f01000` addr
  `0x34`), MM8013A fuel gauge (I2C7 `0x11d02000` addr `0x55`).
- Default OS profile: `macos-27.3-26C5035r` (arm64e, xnu-12377) in `board.toml`;
  the iPadOS 27.0.1 bring-up profile stays selectable with `--os ipados-27`.
  The UniXNU framework is pinned by `ci/framework-revision`
  (`e839161d2405ef2fcb4bea26ba72e6203aabc1bf`, upstream `main`).
- Bootloader facts: stock LK does not implement `fastboot boot`; slot is `_a`.
  `boot_a` is 64 MiB, `vendor_boot_a` carries the FAT16 `TB375FCESP` volume
  (LK rejects an outer FAT larger than about 35 MiB), and flashing uses
  `fastboot-noclear` (LK USB is about 320 KiB/s with a 30 s idle timeout).
  Stock `init_boot_a` is left untouched. LUN2 GPT has 82 entries (`sdc1..82`):
  `sdc79=super`, `sdc80=userdata`, `sdc81=mrdump`, `sdc82=flashinfo`.

## Read first

Read this README and the following UniXNU documentation before changing the port:

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [device repository](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components), UniXNU `components.toml` |
| Hardware | [Device tree](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), `soc/mt6897/soc.toml`, `dts/mt6897.dtsi`, `dts/tb375fc.dts` |
| Component | Its site page, README, catalog build command, dependencies and source |
| Kernel | [Source and patches](https://unixnu.com/xnu/source-and-patches), [patch reference](https://unixnu.com/xnu/patch-reference), selected OS profile |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up) |
| Migration | [Migration](https://unixnu.com/porting/migration) |
| Record | [`porting.toml`](porting.toml), [record guide](https://unixnu.com/porting/records), [UFS guide](https://unixnu.com/porting/ufs) |

## Read-only principle

- Treat existing tracked files as read-only unless the task explicitly authorizes
  editing them. Do not add unrelated files or change files while another agent or
  operator is building in this checkout.
- Device access is read-only until the operator explicitly approves unlocking and
  flashing. Scripts and CI never flash a device or write a tablet partition.
- On the device, the UFS diagnostic recorder is the only controller owner and
  writes only its two reserved TBKL slots in `mrdump` (LUN2 base block 62410744 (8+256 sdc81 mrdump),
  slots 64000 and 64009, 9 x 4096-byte blocks each). The owner-root adapter is
  read-only and bounds its LUN2 window.
- Vendor firmware, Apple IPSW members, extracted kernelcaches, Data seeds, SDKs,
  device-unique serials/MACs and private keys stay out of Git. Firmware belongs
  in the ignored `.cache/firmware/` and is described by `proprietary-files.txt`.

## Work

Search the catalog and inspect existing component interfaces before adding code.
The upstream catalog currently has no MediaTek SoC or Mali component: the
bootstrap set is the ARM generic platform (`ArmDTPlatform`, `ArmCpu`,
`XnuPrelink`, `DarwinBoot`), `GopFramebuffer`, `VerifiedRoot` and `RamBlock`.
Do not substitute Qualcomm drivers (`Adreno*`, `Qcom*`, `Ath12kWifi`) or claim
them for this board. Use canonical component IDs and preserve runtime
identifiers recorded in the catalog. Shared SoC resources and operations belong
in the selected SoC source (`soc/mt6897`); reusable drivers belong in their
component repositories.

Validate hardware ranges, CPU affinities, interrupts and firmware hashes against
board evidence. The read-only stock collection of 2026-12-27 is the reference
for identity, DT topology, interrupts, by-name partitions and vendor firmware
names; missing fields need a root capture before they are treated as facts.
Keep `board.example` absent/false and keep `unixnu.lock` committed after fetch.

## Build constraints

- The arm64e kernel and prelink need **real Apple clang**: Xcode 26.6 on a
  standard `macos-26` GitHub-hosted runner or a Mac. An LLVM build that merely
  accepts `-target arm64e` cannot compile the XNU headers because they require
  the fourth `__ptrauth` qualifier argument and `authenticates-null-values`.
  Do not strip pointer-auth qualifiers or add a fallback.
- `ci/framework-revision` must match the UniXNU checkout; main no longer needs
  an extra framework patch before building.
- Use `--os macos-27` with `configs/tb375fc_macos_defconfig` (4 KiB pages) for
  the macOS 27.3 profile. `bootstrap_defconfig` remains the iPadOS 27.0.1 route.
- AEA decryption, Data seed generation, the payload runtime (`boot_shims`) and
  `build userdata` need macOS (`hdiutil`/`diskutil`/`aea`/`ipsw`, Xcode 26.6).
- `scripts/package.sh` is the upstream template copied verbatim; never edit it.
  It uses the `[package] unixnu`, `[package.defconfig]`, `[arch]`,
  `[userdata]` and `[os_overrides]` tables in `board.toml`.
- The public CI workflow is `.github/workflows/macos27.yml` (jobs
  `kernel-seed-payload`, `userdata` and `firmware-bootimg`);
  `.github/workflows/porting-record.yml` runs the upstream record check.
- `uefi-tb375fc/` is the embedded TB375FC Mu-Silicium platform overlay (no
  build output, no FD). `firmware-bootimg` clones pinned Mu-Silicium `964a886f`
  + Mu_Basecore `7e2a44a`, overlays `uefi-tb375fc/{Platforms,Silicon,Resources,
  BootShim}`, runs `./unixnu build firmware --uefi "$UEFI_DIR" --edk2
  "$EDK2_DIR"` and packs a Plan A `boot.img` with `--ramdisk none`. A Plan B
  `boot.img` with `payload.img` is built on the operator host after unsealing.
  Main's `drivers/DarwinBoot` already contains the Entry.S cache-clean fix, so
  `uefi-tb375fc/patches/darwinboot-entry-poc.patch` (for older frameworks) is
  not applied.

## Preflight

Before any build or device operation:

```sh
./unixnu defconfig tb375fc_macos_defconfig -D ../UniXNU-tb375fc --os macos-27
./unixnu fetch --os macos-27
./unixnu status --json --os macos-27 -D ../UniXNU-tb375fc
./unixnu tree --os macos-27 -D ../UniXNU-tb375fc
python3 scripts/porting-record.py check --device ../UniXNU-tb375fc
```

The platform seed (`UNIXNU_UNIQUE_CHIP_ID`, 8 hex digits) and private keys are
never stored in any repository; use a fork secret or local environment only.
The seed is baked into images and serves one device alone. Download artifacts
from a fork run, then delete the run. `ci/recipient.pem` is only a public
encryption certificate; fork operators must replace it with their own and keep
the private key off GitHub.

For any device work, verify the rescue path and back up stock images first
(GPT, `boot_a`, `vendor_boot_a`, `init_boot_a`, `dtbo_a`, `lk_a`, preloader and
`misc`), keep the device bootable into stock Android, and never run SP Flash Tool
in Format/Format All mode or touch `preloader`, `persist`, `nvram`, `efuse`,
`proinfo` or `misc` without an explicit approved procedure. A boot argument
change requires rebuilding the payload and boot image; keep the kernel command
line below 1000 bytes (`[payload] size_mib = 62` and `[bootimg.image]
ramdisk_max_bytes = 65011712` describe the Plan B-62m window; a larger payload
needs the UEPL 192 MiB window with both values updated) and `boot.img` within
the 64 MiB `boot_a` partition. No
`fastboot boot` is available; do not assume generic flashing tools are safe on
this LK.

Record commands, revisions, output paths, results and unresolved inputs.
Report hardware boot, storage, display, input and GPU results separately.
Finish both new ports and migrations with the same
[repository checklist](https://unixnu.com/porting/device-repository#completion).
Follow [publication](https://unixnu.com/porting/device-repository#publish), add
the `unixnu` GitHub topic, and update the device revision in UniXNU's
`devices.toml`. Keep this README concise.

## Porting record

Read `porting.toml` and the [record guide](https://unixnu.com/porting/records)
before implementation. Update each affected area's findings or evidence with its
code change. The documentation site renders this same record. Follow its schema
and completion levels for maintainer and agent work; only claim `host-verified`
or `device-verified` with an actual command, source revision and accessible log.

## Local builds and boot diagnosis

Copy `local.toml.example` to `local.toml` (ignored by Git) for local module or
source overrides. Copy `unixnu.example.toml` to `unixnu.local.toml` in the UniXNU
checkout for local build inputs (device, UEFI, IPSW, unique chip id, trust cache,
Data seed) using the
[configuration reference](https://unixnu.com/reference/configuration#local-build-inputs).
Read [boot arguments](https://unixnu.com/xnu/boot-arguments#apply-arguments)
before changing the command line. Rebuild the payload and boot image after
argument changes. Use the [green-bar diagnosis](https://unixnu.com/guide/debugging#green-bar)
for stalls at loader handoff; keep the last confirmed stage and relevant logs.

## Hardware adaptation

Follow [Port a device](https://unixnu.com/porting/) in order. Read the
[driver adaptation checklist](https://unixnu.com/porting/drivers) before
selecting components. Follow each subsystem guide for board inputs,
implementation paths, archive integration and expected results. Include
board-package services such as brightness, buttons, Wi-Fi, DSP, battery and CPU
frequency in the porting record.

## License

TB375FC additions use **BSD-2-Clause-Patent** unless otherwise marked. Preserve
upstream notices and the licenses of the source files targeted by patches. See
[LICENSE](LICENSE), [NOTICE.md](NOTICE.md) and the pinned source definitions.
Do not copy code from repositories without a compatible license (in particular
no GPL/AGPL code and no unlicensed files whose only value is documentation).
Apple open-source XNU patches retain their APSL/license notices; Apple binaries,
IPSWs, kernelcaches and kexts are never redistributed.
