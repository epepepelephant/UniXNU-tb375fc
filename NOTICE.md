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

- **UniXNU/UniXNU** `main`, pinned by `ci/framework-revision` at
  `e839161d2405ef2fcb4bea26ba72e6203aabc1bf`, provides the framework, the
  `macos-27.3-26C5035r` and iPadOS public OS profiles, source preparation,
  component builders and prelink flow. Upstream copyright: Copyright (c) 2026,
  UniXNU contributors. License: BSD-2-Clause-Patent.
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

## UEFI platform package

`uefi-tb375fc/` is the TB375FC Mu-Silicium platform overlay from
`sdljwk/tb375fc-unixnu-ci` (`macos27` @ `c5512c019aa7f03c955eb12af07cbfffbbaeb43a`),
BSD-2-Clause-Patent with per-file SPDX headers (AOSP `mkbootimg.py` remains
Apache-2.0). It is built on Mu-Silicium `964a886f` and Mu_Basecore `7e2a44a`,
which are not vendored. See `uefi-tb375fc/NOTICE.md`.

## Proprietary material

IPSW members, Apple's proprietary kexts, extracted kernelcaches, SDKs, Data
seeds and assembled mixed kernels or payloads are not released as open-source
source or plaintext artifacts. The public CI may transiently process the
profile's inputs, subject to their terms, and only returns its results
encrypted for the operator (OpenSSL CMS to `ci/recipient.pem`); Actions caches
hold only ciphertext produced with `KERNEL_CACHE_KEY`.
The recipient's private key is not part of this repository or any workflow.
This project's source license grants no rights to Apple's proprietary software.

The public repository is for reproducible, reviewable development. It is not an
Apple software mirror or a claim that all material needed for a bootable image
is open source.

## sdljwk/tb375fc-unixnu-ci macOS 27.3 device additions

From `sdljwk/tb375fc-unixnu-ci` branch `macos27` at
`c5512c019aa7f03c955eb12af07cbfffbbaeb43a` (repository-level LICENSE
BSD-2-Clause-Patent, unless a file says otherwise):

- BSD-2-Clause-Patent (per-file SPDX): `package/macos-gop/*`,
  `package/macos-eth/Tb375fcEthernet.cpp`, `package/Tb375fcUfsTransport.c/.h`,
  `package/Tb375fcPersistStore.cpp`, `package/Tb375fcWatchdogPolicy.c`,
  `package/Tb375fcDiag.c/.h`, `package/Tb375fcDiagGlue.c`,
  `package/Tb375fcUfs.cpp`, `package/touch-m4/Tb375fcHidSlots26C5035r.h`,
  `package/touch-m4/Tb375fcTouchHidMacos.cpp`,
  `package/touch-m4/nvt_fw_tm_embedded.h`,
  `package/mali-m5/mali_csffw_embedded.h`, `package/aks-m2/*`,
  `scripts/build-tb375fc-macos-gop.py`.
- MIT: `package/touch-m4/{Mt6897Spi.c,.h,Nvt36532Protocol.c,.h,Tb375fcTouchProbe.cpp,
  Tb375fcTouchBoard.h,OriginalHidDeviceABI.h,Tb375fcTouchHid.cpp,
  Tb375fcStylusHid.cpp,Tb375fcButtonsHid.cpp,Tb375fcButtonsProbe.cpp}`,
  `package/mali-m5/{Tb375fcMaliDriver.cpp,Tb375fcMaliProbeGlue.cpp,
  Tb375fcAgxAccel.cpp,Tb375fcAgxAccelMacos.cpp,Tb375fcMaliABI.h,
  Tb375fcVdec.cpp,Tb375fcVdec.h,Tb375fcVdecAbi.h}`, `package/backlight-m7/*`,
  `ci/Tb375fcMacos27Tunings.mm`.
- No per-file SPDX, covered by the source repository BSD-2-Clause-Patent
  notice (retain this NOTICE): `package/macos-power/Tb375fcPower.cpp`,
  `scripts/build-tb375fc-macos-services.py`,
  `scripts/legacy-display-26C5035r.json`, `scripts/net-ether-26C5035r.json`,
  `ci/macos15-metal4-compat.h`, `ci/macho-self-bind-weak-imports.py`,
  `package/touch-m4/*.S`, `package/gop-m3/*`, `package/stage4_deferred_metaclass.h`.
- The ABI JSON fixtures are symbol/slot metadata derived from the user's own
  IPSW/DSC, not Apple code; no Apple binary is stored. `patches/xnu-12377/*`
  keep the Apple XNU/APSL terms of the files they patch.

Local modifications for the 8+256 device (not sdljwk's 8+128): UFS LBA
constants in `Tb375fcDiag.c` (mrdump 62,410,744), `Tb375fcUfsTransport.c`
(write zone 33,311,879..62,148,599), `Tb375fcPersistStore.cpp` (GPT checks for
`macos` #85 and 96 GiB `userdata`, plus `native_ufs_store_readv`),
`Tb375fcUfs.cpp` read allowlist, `patches/xnu-12377` (kmem_io 512 MiB,
lockdown sysctl ANYBODY, NativeSandboxGrantAll), `board.toml`,
`configs/tb375fc_macos_defconfig` and the `build-tb375fc-macos-gop.py`
GopFramebuffer anchor for UniXNU main `526b52c`.
