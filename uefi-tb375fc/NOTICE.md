# Source provenance and distribution boundary

## Original device integration

TB375FC diagnostics, glue, UFS root integration, DTS/configuration, CI and host
tools are published as source under BSD-2-Clause-Patent unless a file says
otherwise. The recorder and storage transport were ported from this device's
earlier UEFI/16.5 implementation; addresses, DMA layout and storage windows are
TB375FC-specific.

The public snapshot originates from the project's bootstrap device branch
and its staged read-only-root changes. Private Git history, workflow runs,
artifacts, caches, machine credentials and hardware identity seeds are **not**
part of this publication.

## Upstream work

- **UniXNU/UniXNU**, pinned by `ci/framework-revision`, provides the framework,
  public OS profiles, source preparation, component builders and prelink flow.
  Upstream copyright: Copyright (c) 2026, UniXNU contributors.
  License: BSD-2-Clause-Patent.
- **UniXNU/UniXNU-sheng** supplies the 27.x bring-up patches
  (`zzzz-sheng-ipados27-bringup.patch`, CPU-idle, AMP and audio-addon patches),
  and the source-storage publication/late-class-registration design.
  Its copyright and BSD-2-Clause-Patent notice are retained in `LICENSE`.
- **Allenwdk/UniXNU-uke** supplies the bootstrap organization and physical/video
  console patch reference, and its `package/UkeLastLog.c` informed the
  independent console/msgbuf tails. Original upstream notices still apply.
- **UniXNU-tb365fc** is the layout/MTK LK-to-UEFI reference, not a source of
  TB375FC peripheral addresses.
- **UniXNU/RamBlock** provides the IOBlockStorageDevice interface reference.
- **UniXNU/VerifiedRoot**, catalog-pinned at
  `974f043d0c71ba2e60331483a41c6c6d35274ee3`, supplies RSA3072/SHA256
  policy parsing, block verification and the source-XNU crypto adapter.
- Root-policy handoff and mounted-device queries are adapted from
  **UniXNU/UniXNU-sheng** (`689400177f93219a38bd7cf5ae2e9f5782adc594`),
  `package/SourceRootPolicies.cpp` and `package/SourceRootBinding.cpp`.
  The full envelope is copied read-only before validation. Header-only policies
  are not supported by this adapter.
- **none24smu/UniXNU**, `ios26-ufs-owner-root` at
  `a8b90c0c645fd62ae850cd43e80c87bab4cc157d`, informed the mounted/rootdev
  equality, read-only media and integrity-failure-latch requirements. Its
  transport, non-PAC profile and userdata rewriting are not imported.
- **mouseos/UniXNU-a04br3** (`a8905ba`) is the independent owner-public-key
  build integration reference. All these UniXNU components retain their
  BSD-2-Clause-Patent licenses.
- Apple open-source **XNU**, **IOStorageFamily**, **IOHIDFamily**, libpthread,
  libdispatch and other dependencies are fetched at recorded commits, not
  vendored as binaries. The IOStorageFamily pin is
  `7edb88fbae296fb7c8ce2f64e115e116e566d51c`.

Patches do **not** relicense the Apple or other third-party files they target.
Retain the original copyright/license headers when applying them. Apple
open-source licenses (including APSL where applicable) and any other
per-component licenses continue to apply.

## Proprietary material

IPSW members, Apple's proprietary kexts, extracted kernelcaches, SDKs and
assembled mixed kernels are not released as open-source source or plaintext
artifacts. The public CI may transiently process the profile's inputs, subject
to their terms, and only returns its mixed result encrypted for the operator.
The recipient's private key is not part of this repository or any workflow.
This project's source license grants no rights to Apple's proprietary software.

The public repository is for reproducible, reviewable development. It is not an
Apple software mirror or a claim that all material needed for a bootable image
is open source.

## TB375FC UEFI platform package provenance

The `uefi-tb375fc/` directory is the TB375FC Mu-Silicium platform overlay copied
from `sdljwk/tb375fc-unixnu-ci` branch `macos27` at commit
`c5512c019aa7f03c955eb12af07cbfffbbaeb43a` (`uefi-tb375fc/`), with the
repository-level `LICENSE` (BSD-2-Clause-Patent) and per-file SPDX headers
retained. `Resources/Scripts/mkbootimg.py` keeps its AOSP Apache-2.0 header.

It builds on (and does not vendor) Mu-Silicium
`964a886f3d1ad3f35137435b11287c8d6827437b` (`Common/Mu`,
`Common/Mu_OEM_Sample`, `Silicon/Silicium`) and Mu_Basecore
`7e2a44a7129856365a8d71eff83de38877b47e66` (release/202511), fetched at build
time. Board-side changes: Tb375fcDisplayFix added to the FV and APRIORI with
OVL0/OVL1 MMIO windows; UniXNUDxe added to DXE.inc; unified 8 MiB FD at
0x40000000, 0x45001000 stack and 72 MiB payload transport window behind the
FD; Tb375fcRamDisk decodes an LZMA-compressed UEPL payload container into the
256 MiB window at 0xC0000000 so macOS 27.3's payload fits the 64 MiB boot_a
image; PlatformSec keeps the LK watchdog (no DisableWatchDogTimer); firmware
DTS framebuffer is 2944x1840; no UFS diagnostic or PersistStore write path is
included.

`Platforms/Lenovo/tb375fcPkg/Drivers/Tb375fcRamDisk/Lzma/` contains the LZMA
SDK 19.00 decoder (`LzmaDec.c`, `LzmaDec.h`, `7zTypes.h`, `Compiler.h`,
`Precomp.h`, Igor Pavlov, public domain) and EDK II's `UefiLzma.h` (Copyright
(c) 2009, Intel Corporation, BSD-2-Clause-Patent), copied unmodified from
Mu_Basecore `7e2a44a7129856365a8d71eff83de38877b47e66`
(`MdeModulePkg/Library/LzmaCustomDecompressLib`). The UEPL container layout
comes from otti83/hackiOS-TB375FC-pub (`uefipl.h`, v3 header with LZMA flag);
only the format was reused, the packing and decoding code here is our own.
