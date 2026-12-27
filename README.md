# UniXNU for Lenovo TB375FC

Device repository for porting [UniXNU](https://github.com/UniXNU/UniXNU) to the
**Lenovo TB375FC** (Lenovo Xiaoxin Pad Pro 12.7 2025, MediaTek MT6897 / MT8792,
8 GiB RAM, 256 GiB UFS, 2944x1840 120 Hz display).

> Experimental, board-specific research port. It is not a usable macOS or
> iPadOS distribution and nothing here is qualified for daily use or for
> another device.

## Status

- Baseline: UniXNU `main` at the commit pinned in `ci/framework-revision`
  (`e839161d2405ef2fcb4bea26ba72e6203aabc1bf`).
- Default OS profile: `macos-27.3-26C5035r` (arm64e, xnu-12377). The iPadOS
  27.0.1 bring-up profile remains selectable with `--os ipados-27`.
- Kernel, package and payload configuration for macOS 27.3 exists in
  `board.toml` and `configs/tb375fc_macos_defconfig` (4 KiB pages). Booting the
  macOS kernel, the Data seed and the payload onto hardware is not yet verified;
  display, touch, storage, Wi-Fi and GPU support are incomplete.
- `uefi-tb375fc/` is the TB375FC Mu-Silicium platform overlay (8 MiB FD at
  `0x40000000`, BootShim, DisplayFix, Keypad, UniXNUDxe, DarwinBoot). CI
  overlays it onto a pinned Mu-Silicium `964a886f` + Mu_Basecore `7e2a44a`
  checkout to build `SILICIUM_UEFI.fd` and a Plan A `boot.img`.
- The macOS 27.3 profile uses the **UEPL-LZMA** payload transport
  (`[os_overrides."macos-27.3-26C5035r".payload] size_mib = 256`,
  `[bootimg] max_image_bytes = 67108864`, `[bootimg.image] ramdisk_max_bytes =
  75497472`): BootShim + the 8 MiB FD + a gzip/LZMA container of the 256 MiB
  FAT payload behind the FD at `0x40800150`, decoded by `uefi-tb375fc/` into
  `0xC0000000`. The base iPadOS profile keeps the Plan B-62m window.
- macOS 27.3 device drivers from `sdljwk/tb375fc-unixnu-ci` (`macos27`,
  `c5512c0`) are merged: `package/macos-gop` (GOP display/EDID), `macos-eth`
  (en0 TimeSync), `macos-power` (battery/backlight), `touch-m4` (NT36532 HID),
  `mali-m5` (CSF/AGX/VDEC), and the shared UFS transport, persistent Data
  store and diagnostic recorder adapted to the 8+256 GiB partition layout.
  Touch/GPU stay behind `touch=1..4` / `mali=4` boot arguments; see
  `NOTICE.md` for source, licenses and local changes.

## Repository layout

| Path | Purpose |
| --- | --- |
| `board.toml` | Board description, OS profiles and overrides, partitions, payload and runtime settings |
| `configs/` | Kernel defconfigs (`tb375fc_macos_defconfig`, 4k variant, iPadOS bootstrap) |
| `dts/`, `soc/mt6897/` | Board device tree and the embedded MT6897 SoC profile |
| `package/` | Board kernel package: stubs, storage adapter and diagnostic recorder |
| `patches/` | XNU patch series targeting this board |
| `scripts/` | Device helpers (`build-tb375fc-*.py`, upstream `package.sh`) |
| `uefi-tb375fc/` | Mu-Silicium platform overlay for TB375FC (license/notice included, no build output) |
| `ci/` | CI helpers: framework pin, encrypted cache, CMS seal/unseal, public recipient certificate, `make-bootimg-uepl.py`, `finalize-boot-a.py` (64 MiB boot_a with stock vbmeta/AVBf footer) |
| `.github/workflows/` | `macos27.yml` (manual build) and `porting-record.yml` |
| `proprietary-files.txt` | Firmware inputs expected on the operator host (never committed) |
| `porting.toml` | Machine-checked porting record |

## Building

Requirements: UniXNU `main` (or newer) checked out next to this repository, a
macOS host with **Xcode 26.6** (real Apple clang; the arm64e kernel headers
need the four-argument `__ptrauth` qualifier), and the host tools listed in
`.github/workflows/macos27.yml`.

```sh
git clone https://github.com/UniXNU/UniXNU.git UniXNU
git -C UniXNU checkout "$(cat UniXNU-tb375fc/ci/framework-revision)"
cd UniXNU
./unixnu defconfig tb375fc_macos_defconfig -D ../UniXNU-tb375fc --os macos-27
./unixnu fetch --os macos-27
./unixnu build kernel payload --os macos-27 --init-data \
  --unique-chip-id <8-hex-digit-platform-seed>
./unixnu build userdata --os macos-27
```

`--init-data` creates the first-install Data seed and needs `sudo -n` (or root)
for `scripts/make-macos-data-seed.py`. Keep the generated `runtime/data.dbr`
seed: it is the installation identity and is bound into the kernel by
`runtime.bind_seed()`. Set `UNIXNU_LAB_PASSWORD` (and optionally
`UNIXNU_LAB_USER`) for the local administrator account created in the seed.
Copy `local.toml.example` to the ignored `local.toml` for local module
overrides, and use `unixnu.local.toml` in the UniXNU checkout for local IPSW or
UEFI paths. `scripts/package.sh` is the fixed upstream packaging entry point;
do not edit it.

## CI

`.github/workflows/macos27.yml` runs only on manual `workflow_dispatch` and has
these jobs:

- `firmware-fd` (`ubuntu-24.04`): clones pinned Mu-Silicium `964a886f`
  and Mu_Basecore `7e2a44a`, overlays the embedded `uefi-tb375fc/` platform
  package and builds `SILICIUM_UEFI.fd` plus the device tree, published as an
  encrypted artifact for `kernel-seed-payload`.
- `kernel-seed-payload` (`macos-26` / `macos-26-intel` matrix, the two hosted
  images with Xcode 26.6; `runner_kernel` pins one label): builds
  `kernel.macho`, `payload.img` and `data.dbr`
  (`./unixnu build kernel payload --os macos-27 --init-data`), then packs
  `boot.img` with `ci/make-bootimg-uepl.py` (UEPL-LZMA container). When the
  optional secret `TB375FC_STOCK_VBMETA_B64` is set it also runs
  `ci/finalize-boot-a.py` to produce the flashable 64 MiB `boot_a.img` (raw
  `boot.img` is kept for debugging); without the secret only the raw image is
  produced and must be finalized on the operator host.
- `userdata` (matrix over `macos-26`, `macos-26-intel`, `macos-15`,
  `macos-15-intel`; `runner_userdata` pins one label): prefetches and decrypts
  each AEA window one at a time, deleting each `.aea` archive immediately
  (`ci/prefetch-userdata-aea.py`) to fit the hosted runner's disk, builds
  `userdata-root.img`, drops the decrypted cache and raw image, compresses it
  (`zstd --sparse`), splits it into 1536 MiB chunks and encrypts each chunk
  separately. Matrix legs share one canonical artifact name (`overwrite: true`);
  check the artifact list if a leg was cancelled while queued.
- `firmware-bootimg` (`ubuntu-24.04`): builds the FD and a payload-less
  Plan A `boot.img` for bring-up; the payload boot image comes from
  `kernel-seed-payload`.

Required repository secrets:

| Secret | Use |
| --- | --- |
| `UNIXNU_UNIQUE_CHIP_ID` | 8 hex digit platform seed baked into the ADT/payload |
| `UNIXNU_LAB_PASSWORD` | Local administrator password in the Data seed (the workflow fails if unset) |
| `KERNEL_CACHE_KEY` | Optional; encrypts the Actions cache (XNU objects and Data seed) |
| `TB375FC_STOCK_VBMETA_B64` | Optional; base64 of the stock vbmeta blob from the operator's own official 091 `boot.img` (Lenovo firmware; never committed). When set, CI emits 64 MiB `boot_a.img` |

Every artifact containing build output is encrypted with OpenSSL CMS
(AES-256-GCM, RSA-OAEP-SHA256) to `ci/recipient.pem`; ciphertexts and redacted
text logs are kept for 1 and 7 days respectively. Only the operator holds the
matching private key off GitHub. Plaintext kernels, payloads, seeds, IPSW
members and firmware are never uploaded, and the cache is encrypted with
`ci/cache-crypt.sh`.

On the operator host, verify and decrypt a downloaded artifact into a new
directory:

```sh
python3 ci/unseal.py --help   # full verification rules and manual OpenSSL commands
python3 ci/unseal.py --dir downloaded/ --out unsealed/ \
  --key /path/to/recipient.key --repo OWNER/UniXNU-tb375fc \
  --commit <full-reviewed-sha> --run <run-id> --attempt <attempt>
```

Delete the public artifacts after downloading (`gh run delete <run-id>`).
`ci/unseal.py` verifies the certificate hash, run identity, ciphertext and
plaintext digests; for the userdata artifact it concatenates the chunks into
`userdata-root.img.zst`. It never flashes or writes a device partition.

A Plan B `boot.img` carrying `payload.img` is assembled on the operator host
after unsealing the kernel job outputs, using the same overlayed UEFI checkout:

```sh
./unixnu bootimg --os macos-27 --uefi /path/to/uefi-tb375fc \
  --dtb <tree>/build/tb375fc/tb375fc.dtb --ramdisk <payload.img>
```

### Flashing `boot_a`: finalize the 64 MiB partition image first

The raw `boot.img` (Android boot v4, ~34–64 MiB) is **not** a `boot_a`
partition image. TB375FC LK locates the boot vbmeta through the AVB footer in
the last 64 bytes of the 64 MiB `boot_a` partition; without it LK halts with
`Magic is incorrect` / `g_boot_info.hdr_loaded`. Stock vbmeta is Lenovo
firmware and is not in this repository. On the operator host, take the vbmeta
from your own official 16.0.20.091 firmware (`image/boot.img`, sha256
`d791c0d8…`) and run:

```sh
# whole stock partition input (preferred; extracts vbmeta + footer from it)
python3 ci/finalize-boot-a.py --boot boot.img \
  --stock-partition /path/to/091/image/boot.img \
  --out boot_a-tb375fc-macos27.img --report boot_a.json
# or from a raw 1664-byte vbmeta blob extracted at footer vbmeta_offset 0xfbf000
python3 ci/finalize-boot-a.py --boot boot.img --vbmeta stock-vbmeta.bin \
  --out boot_a-tb375fc-macos27.img --report boot_a.json
```

The output is 67,108,864 bytes: the boot image, the stock vbmeta blob
byte-for-byte at the next 4 KiB boundary after it, zero fill, and an `AVBf`
footer v1.0 at `0x3ffffc0` pointing at the relocated vbmeta. Its self-signature
stays valid; the image hash in the stock descriptor no longer matches, which an
unlocked (orange) bootloader accepts. This follows the method verified on this
device family by otti83's `avbfooter.py`. The script validates the boot header,
gzip kernel + appended DTB, vbmeta structure, output size and footer before
writing; a report JSON records all sizes and SHA-256 digests. For CI use, set
the `TB375FC_STOCK_VBMETA_B64` secret to the base64 of the 1664-byte vbmeta
blob (`base64 -w0 stock-vbmeta.bin`); never commit the blob itself.

## Safety

- Flashing, unlocking and partitioning are operator actions outside CI; back
  up and verify a rescue path first.
- Do not put Apple binaries, IPSWs, kernelcaches, firmware blobs, device-unique
  identifiers, Data seeds or private keys in this repository.
- Keep the kernel command line below 1000 bytes.

## License and attribution

TB375FC additions are **BSD-2-Clause-Patent** unless otherwise marked.
Upstream notices and the licenses of patched files remain in force. See
[LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).
