/** @file
  TB375FC: find the boot-image payload FAT volume in DRAM and publish it.

  Why this driver exists
  ----------------------
  UniXNURamDiskDxe learns the ramdisk range from the device tree the vendor
  bootloader hands over in x0, through a GUID HOB that Mu-Silicium SEC never
  builds on MT6897 (Sec/AArch64/ModuleEntryPoint.S replaces x0 with the stack
  base before the C entry). UniXNU then falls back to its built-in menu, which
  has no payload entry, and BDS ends with "failed to find an operating system".

  What is published
  -----------------
  The payload is either a raw FAT volume, or a compressed "UEPL" container
  (LZMA_ALONE stream, otti83 uefipl.h layout) placed behind the firmware volume:

      0x40000000  firmware volume, 8 MiB (LK kernel_addr / FD_BASE)
      0x40800150  Plan B transport area inside the reserved window
                  0x40800000..0x45001000 (MemoryMapLib.c):
                    - raw FAT volume labelled TB375FC, or
                    - UEPL container {magic, flags, size, dest=0xC0000000,
                      sha256, crc32, data_off=0x1000, csize, ccrc32} + LZMA
                      stream, decoded here into 0xC0000000
      0xC0000000  UEPL payload FAT volume destination, up to 256 MiB
                  (MemoryMapLib.c reserves 0xC0000000..0xCFFFFFFF so neither
                  the UEFI stack nor the DXE heap can overwrite it)

  The volume is therefore not searched for: the addresses are fixed build
  products.  The LZMA decode keeps the transported bytes inside the 64 MiB
  boot_a partition: the 136 MiB macOS 27.3 kernel.macho plus the Data seed
  compress to well under the transport window, while the decoded FAT keeps its
  full logical size at 0xC0000000.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

#include "Lzma/LzmaDec.h"

//
// gEfiEventExitBootServicesGuid (27ABF055-B1B8-4C26-8048-748F37BAA2BD).
// Declared in MdePkg/Include/Guid/EventGroup.h, but the definition lives in a
// library this module does not link against (lld-link: undefined symbol), so
// the value is repeated here.
//
STATIC CONST EFI_GUID  mExitBootServicesGuid = {
  0x27ABF055, 0xB1B8, 0x4C26, { 0x80, 0x48, 0x74, 0x8F, 0x37, 0xBA, 0xA2, 0xBD }
};

#define TB375FC_PLANB_BASE        0x40800150ULL   /* transport area appended directly behind the FD */
#define TB375FC_RAMDISK_BASE      0xC0000000ULL   /* 256 MiB UEPL payload destination in DDR Free 14 */
#define TB375FC_BLOCK_SIZE        512U
#define TB375FC_LABEL             "TB375FC"

//
// UEPL container (otti83 uefipl.h v3 layout): 80-byte header in its own 4 KiB
// block, then the LZMA_ALONE stream.  Produced by ci/make-bootimg-uepl.py.
//
#define TB375FC_UEPL_MAGIC          0x4C504555U   /* "UEPL" */
#define TB375FC_UEPL_FLAG_CRC32     0x00000001U
#define TB375FC_UEPL_FLAG_LZMA      0x00000002U
#define TB375FC_UEPL_FLAGS          (TB375FC_UEPL_FLAG_CRC32 | TB375FC_UEPL_FLAG_LZMA)
#define TB375FC_UEPL_DATA_OFF       0x00001000U
#define TB375FC_UEPL_LZMA_HEADER    13U           /* 5-byte props + 8-byte size */
#define TB375FC_UEPL_MAX_FAT        0x10000000ULL /* 256 MiB destination window */

//
// Transport window behind the FD: 0x40800150 up to the UEFI stack at
// 0x45001000 (MemoryMapLib.c TB375FC_PAYLOAD_END, tb375fc.dsc
// PcdCPUCoresStackBase).  The 64 MiB boot_a limit is tighter in practice.
//
#define TB375FC_UEPL_CONTAINER_MAX  (0x45001000ULL - TB375FC_PLANB_BASE)

typedef struct {
  UINT32  Magic;
  UINT32  Flags;
  UINT64  Size;              /* uncompressed FAT size in bytes */
  UINT64  Dest;              /* must be 0xC0000000 */
  UINT8   Sha256[32];        /* of the FAT; record only */
  UINT32  Crc32;             /* zlib CRC-32 of the FAT */
  UINT32  DataOffset;        /* 0x1000 */
  UINT64  CompressedSize;    /* LZMA_ALONE stream bytes */
  UINT32  CompressedCrc32;   /* zlib CRC-32 of the stream */
  UINT32  Reserved;
} TB375FC_UEPL_HEADER;

STATIC_ASSERT (sizeof (TB375FC_UEPL_HEADER) == 80, "UEPL header layout is 80 bytes");

//
// Bring-up beacon. This board has no reachable UART while the firmware runs
// (the user's "serial" is the USB gadget that only exists in Linux), and the
// UniXNU menu owns the panel, so a hang after the menu is drawn leaves no
// trace at all. Paint a band the moment ExitBootServices is signalled: that
// is the last instant the firmware still runs, and it tells the two failure
// modes apart - band visible means the hang is past the hand-off (DarwinBoot
// or XNU), band absent means the firmware itself stopped before jumping.
//
// 0xFC16F000 is the "Display Reserved" region in MemoryMapLib.c (active scanout
// row 0 measured on hardware), 2944 x 1840 x 32 bpp.
//
#define TB375FC_FB_BASE        0xFC16F000ULL
#define TB375FC_FB_WIDTH       2944U
#define TB375FC_BEACON_ROWS    64U
#define TB375FC_BEACON_COLOR   0xFFFF00FFU      /* magenta, BGRA */

//
// MediaTek MT6897 TOPRGU hardware watchdog restart register.
// LK hands off with TOPRGU armed (~30 s, MODE=0x7d).  Never write MODE
// (0x1C00A000); only kick the counter via WDT_RESTART during UEPL decode and
// bounded boot-services wait so real hangs still reset back to Android.
//
#define TB375FC_WDT_RESTART_REG       0x1C00A008ULL
#define TB375FC_WDT_RESTART_KEY       0x00001971U
#define TB375FC_LZMA_PET_CHUNK        (4U * 1024U * 1024U)
#define TB375FC_WDT_PET_PERIOD_100NS  (5ULL * 1000ULL * 1000ULL * 10ULL) /* 5 s */
#define TB375FC_WDT_PET_MAX_TICKS     36U                                /* 180 s */


STATIC EFI_BLOCK_IO_MEDIA  mMedia;
STATIC UINT8               mRawDevicePath[sizeof (VENDOR_DEVICE_PATH) + sizeof (EFI_DEVICE_PATH_PROTOCOL)];
STATIC UINT64              mVolumeBase;
STATIC EFI_EVENT           mWdtPetEvent;
STATIC UINT32              mWdtPetTicks;

STATIC
EFI_STATUS
EFIAPI
RamDiskReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  );

STATIC
EFI_STATUS
EFIAPI
RamDiskReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  OUT VOID                  *Buffer
  );

STATIC
EFI_STATUS
EFIAPI
RamDiskWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  );

STATIC
EFI_STATUS
EFIAPI
RamDiskFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  );

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mMedia,
  RamDiskReset,
  RamDiskReadBlocks,
  RamDiskWriteBlocks,
  RamDiskFlushBlocks
};

/**
  Pet the MediaTek TOPRGU hardware watchdog without altering MODE.
**/
STATIC
VOID
PetToprguWatchdog (
  VOID
  )
{
  MmioWrite32 ((UINTN)TB375FC_WDT_RESTART_REG, TB375FC_WDT_RESTART_KEY);
}

/**
  Bounded periodic timer callback that keeps TOPRGU alive during menu wait
  and DarwinBoot payload loading, then auto-stops after ~180 s so real hangs
  still trigger a hardware reset.
**/
STATIC
VOID
EFIAPI
Tb375fcWdtPetCallback (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Context;

  if (mWdtPetTicks >= TB375FC_WDT_PET_MAX_TICKS) {
    gBS->SetTimer (Event, TimerCancel, 0);
    return;
  }

  mWdtPetTicks++;
  PetToprguWatchdog ();
}

/**
  Check whether Address starts a FAT boot sector carrying the payload label.

  @param[in]  Address  Candidate sector address.
  @param[in]  MaxSize  Maximum permitted volume size in bytes.
  @param[out] Size     Volume size in bytes when the sector matches.

  @retval TRUE   The sector is a FAT boot sector labelled TB375FC.
  @retval FALSE  Anything else.
**/
STATIC
BOOLEAN
IsPayloadFat (
  IN  UINTN   Address,
  IN  UINT64  MaxSize,
  OUT UINT64  *Size
  )
{
  UINT8   Sector[TB375FC_BLOCK_SIZE];
  UINT16  Signature;
  UINT16  SectorCount16;
  UINT32  SectorCount32;
  UINTN   Index;
  BOOLEAN LabelFound;

  if ((Address == 0) || (Address > 0xFFFFFFFFFFULL)) {
    return FALSE;
  }

  CopyMem (Sector, (VOID *)Address, TB375FC_BLOCK_SIZE);

  Signature = (UINT16)(Sector[510] | (Sector[511] << 8));
  if (Signature != 0xAA55) {
    return FALSE;
  }

  /* FAT16 keeps the label at 0x2B, FAT32 at 0x47. */
  LabelFound = FALSE;
  for (Index = 0; Index < sizeof (TB375FC_LABEL) - 1; Index++) {
    if (Sector[0x2B + Index] != (UINT8)TB375FC_LABEL[Index]) {
      LabelFound = FALSE;
      break;
    }

    LabelFound = TRUE;
  }

  if (!LabelFound) {
    for (Index = 0; Index < sizeof (TB375FC_LABEL) - 1; Index++) {
      if (Sector[0x47 + Index] != (UINT8)TB375FC_LABEL[Index]) {
        LabelFound = FALSE;
        break;
      }

      LabelFound = TRUE;
    }
  }

  if (!LabelFound) {
    return FALSE;
  }

  SectorCount16 = (UINT16)(Sector[19] | (Sector[20] << 8));
  SectorCount32 = (UINT32)Sector[32] | ((UINT32)Sector[33] << 8) |
                  ((UINT32)Sector[34] << 16) | ((UINT32)Sector[35] << 24);
  *Size = SectorCount16 != 0
            ? (UINT64)SectorCount16 * TB375FC_BLOCK_SIZE
            : (UINT64)SectorCount32 * TB375FC_BLOCK_SIZE;
  return (*Size >= TB375FC_BLOCK_SIZE) && (*Size <= MaxSize);
}

/**
  Publish Address as a read-only block device.

  @param[in] Base  Volume start.
  @param[in] Size  Volume length in bytes.

  @retval EFI_SUCCESS  The protocols were installed.
**/
STATIC
EFI_STATUS
Publish (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                Handle;
  VENDOR_DEVICE_PATH        *Vendor;
  EFI_DEVICE_PATH_PROTOCOL  *End;

  mVolumeBase             = Base;
  mMedia.MediaId          = 1;
  mMedia.RemovableMedia   = FALSE;
  mMedia.MediaPresent     = TRUE;
  mMedia.LogicalPartition = FALSE;
  mMedia.ReadOnly         = TRUE;
  mMedia.WriteCaching     = FALSE;
  mMedia.BlockSize        = TB375FC_BLOCK_SIZE;
  mMedia.IoAlign          = 1;
  mMedia.LastBlock        = Size / TB375FC_BLOCK_SIZE - 1;

  Vendor = (VENDOR_DEVICE_PATH *)mRawDevicePath;
  Vendor->Header.Type      = HARDWARE_DEVICE_PATH;
  Vendor->Header.SubType   = HW_VENDOR_DP;
  Vendor->Header.Length[0] = (UINT8)sizeof (VENDOR_DEVICE_PATH);
  Vendor->Header.Length[1] = 0;
  CopyGuid (&Vendor->Guid, &gEfiCallerIdGuid);

  End = (EFI_DEVICE_PATH_PROTOCOL *)(mRawDevicePath + sizeof (VENDOR_DEVICE_PATH));
  End->Type      = END_DEVICE_PATH_TYPE;
  End->SubType   = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  End->Length[0] = (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL);
  End->Length[1] = 0;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  (EFI_DEVICE_PATH_PROTOCOL *)mRawDevicePath,
                  &gEfiBlockIoProtocolGuid,
                  &mBlockIo,
                  NULL
                  );

  DEBUG ((
    DEBUG_ERROR,
    "TB375FC: payload volume 0x%lx (%lu bytes) -> block device (%r)\n",
    Base,
    Size,
    Status
    ));

  return Status;
}

/**
  Read blocks from the located payload volume.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  OUT VOID                  *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != mMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if ((BufferSize % TB375FC_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mMedia.LastBlock) || ((BufferSize / TB375FC_BLOCK_SIZE) > (mMedia.LastBlock + 1 - Lba))) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, (VOID *)(UINTN)(mVolumeBase + Lba * TB375FC_BLOCK_SIZE), BufferSize);
  return EFI_SUCCESS;
}

/**
  Write blocks: the payload volume is read-only.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  return EFI_WRITE_PROTECTED;
}

/**
  Reset the block device: nothing to do for RAM.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  (VOID)This;
  (VOID)ExtendedVerification;
  return EFI_SUCCESS;
}

/**
  Flush the block device: nothing to do for RAM.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

/**
  Paint the bring-up band on the scanned framebuffer when ExitBootServices is
  signalled.

  The callback runs before the boot services are torn down, so gBS->Stall is
  legal here. The band is the only evidence this board can produce after the
  menu has taken the panel.
**/
STATIC
VOID
EFIAPI
Tb375fcExitBootBeacon (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  volatile UINT32  *Pixel;
  UINTN            Count;
  UINTN            Index;

  if (mWdtPetEvent != NULL) {
    gBS->SetTimer (mWdtPetEvent, TimerCancel, 0);
  }

  PetToprguWatchdog ();

  Pixel = (volatile UINT32 *)(UINTN)TB375FC_FB_BASE;
  Count = (UINTN)TB375FC_FB_WIDTH * TB375FC_BEACON_ROWS;
  for (Index = 0; Index < Count; Index++) {
    Pixel[Index] = TB375FC_BEACON_COLOR;
  }

  gBS->Stall (300000);
  PetToprguWatchdog ();
}

//
// LZMA SDK allocator for the probability tables: the decoder only needs the
// probability array (a few KiB); the dictionary is the destination buffer
// itself.  A static buffer keeps this early DXE driver free of pool pressure.
//
STATIC UINT8  mUeplLzmaScratch[64 * 1024];
STATIC UINTN  mUeplLzmaUsed;

STATIC
VOID *
EFIAPI
UeplLzmaAlloc (
  IN ISzAllocPtr  P,
  IN size_t       Size
  )
{
  VOID  *Result;

  (VOID)P;
  if (Size > sizeof (mUeplLzmaScratch) - mUeplLzmaUsed) {
    return NULL;
  }

  Result       = &mUeplLzmaScratch[mUeplLzmaUsed];
  mUeplLzmaUsed += Size;
  return Result;
}

STATIC
VOID
EFIAPI
UeplLzmaFree (
  IN ISzAllocPtr  P,
  IN VOID         *Address
  )
{
  (VOID)P;
  (VOID)Address;
}

/**
  Validate and decode the UEPL container at TB375FC_PLANB_BASE into
  TB375FC_RAMDISK_BASE (0xC0000000).

  @retval EFI_SUCCESS            The container decoded and passed its CRC-32.
  @retval EFI_INVALID_PARAMETER  A header field is out of range.
  @retval EFI_CRC_ERROR          A CRC-32 (stream or FAT) differs.
  @retval EFI_COMPROMISED_DATA   The LZMA stream did not decode to the stated size.
**/
STATIC
EFI_STATUS
EFIAPI
DecodeUeplContainer (
  VOID
  )
{
  CONST TB375FC_UEPL_HEADER  *Header;
  CONST UINT8                *Source;
  CONST UINT8                *SrcCursor;
  UINT8                      *Destination;
  SizeT                      RemainingIn;
  SizeT                      DestinationLength;
  CLzmaDec                   Decoder;
  ELzmaStatus                LzmaStatus;
  SRes                       LzmaResult;
  ISzAlloc                   Alloc;
  UINT32                     HeaderSize;
  UINT64                     FatSize;

  Header = (CONST TB375FC_UEPL_HEADER *)(UINTN)TB375FC_PLANB_BASE;
  if (Header->Magic != TB375FC_UEPL_MAGIC) {
    return EFI_NOT_FOUND;
  }

  if ((Header->Flags != TB375FC_UEPL_FLAGS) ||
      (Header->DataOffset != TB375FC_UEPL_DATA_OFF) ||
      (Header->Dest != TB375FC_RAMDISK_BASE) ||
      (Header->Size == 0) ||
      ((Header->Size % TB375FC_BLOCK_SIZE) != 0) ||
      (Header->Size > TB375FC_UEPL_MAX_FAT) ||
      (Header->CompressedSize <= TB375FC_UEPL_LZMA_HEADER) ||
      (Header->CompressedSize > TB375FC_UEPL_CONTAINER_MAX - TB375FC_UEPL_DATA_OFF)) {
    return EFI_INVALID_PARAMETER;
  }

  Source = (CONST UINT8 *)(UINTN)(TB375FC_PLANB_BASE + TB375FC_UEPL_DATA_OFF);
  PetToprguWatchdog ();
  if (CalculateCrc32 ((VOID *)Source, (UINTN)Header->CompressedSize) != Header->CompressedCrc32) {
    return EFI_CRC_ERROR;
  }

  PetToprguWatchdog ();

  Destination       = (UINT8 *)(UINTN)TB375FC_RAMDISK_BASE;
  DestinationLength = (SizeT)Header->Size;
  SrcCursor         = Source + TB375FC_UEPL_LZMA_HEADER;
  RemainingIn       = (SizeT)Header->CompressedSize - TB375FC_UEPL_LZMA_HEADER;

  if (RemainingIn < 5) {
    return EFI_COMPROMISED_DATA;
  }

  mUeplLzmaUsed = 0;
  Alloc.Alloc   = UeplLzmaAlloc;
  Alloc.Free    = UeplLzmaFree;

  LzmaDec_Construct (&Decoder);
  LzmaResult = LzmaDec_AllocateProbs (&Decoder, Source, LZMA_PROPS_SIZE, &Alloc);
  if (LzmaResult != SZ_OK) {
    return EFI_COMPROMISED_DATA;
  }

  Decoder.dic        = Destination;
  Decoder.dicBufSize = DestinationLength;
  LzmaDec_Init (&Decoder);
  LzmaStatus = LZMA_STATUS_NOT_SPECIFIED;

  while (Decoder.dicPos < DestinationLength) {
    SizeT            PrevDicPos;
    SizeT            TargetLimit;
    SizeT            InProcessed;
    ELzmaFinishMode  FinishMode;

    PetToprguWatchdog ();

    PrevDicPos  = Decoder.dicPos;
    TargetLimit = PrevDicPos + TB375FC_LZMA_PET_CHUNK;
    if ((TargetLimit < PrevDicPos) || (TargetLimit >= DestinationLength)) {
      TargetLimit = DestinationLength;
      FinishMode  = LZMA_FINISH_END;
    } else {
      FinishMode  = LZMA_FINISH_ANY;
    }

    InProcessed = RemainingIn;
    LzmaResult  = LzmaDec_DecodeToDic (
                    &Decoder,
                    TargetLimit,
                    SrcCursor,
                    &InProcessed,
                    FinishMode,
                    &LzmaStatus
                    );
    SrcCursor   += InProcessed;
    RemainingIn -= InProcessed;

    if (LzmaResult != SZ_OK) {
      break;
    }

    if (LzmaStatus == LZMA_STATUS_FINISHED_WITH_MARK) {
      break;
    }

    if (LzmaStatus == LZMA_STATUS_NEEDS_MORE_INPUT) {
      LzmaResult = SZ_ERROR_INPUT_EOF;
      break;
    }

    if ((Decoder.dicPos == PrevDicPos) && (InProcessed == 0)) {
      LzmaResult = SZ_ERROR_DATA;
      break;
    }
  }

  LzmaDec_FreeProbs (&Decoder, &Alloc);
  PetToprguWatchdog ();

  if ((LzmaResult != SZ_OK) || (Decoder.dicPos != (SizeT)Header->Size)) {
    return EFI_COMPROMISED_DATA;
  }

  PetToprguWatchdog ();
  if (CalculateCrc32 (Destination, (UINTN)Header->Size) != Header->Crc32) {
    return EFI_CRC_ERROR;
  }

  PetToprguWatchdog ();

  if (!IsPayloadFat ((UINTN)Destination, Header->Size, &FatSize) || (FatSize > Header->Size)) {
    return EFI_COMPROMISED_DATA;
  }

  HeaderSize = (UINT32)Header->Size;
  DEBUG ((DEBUG_ERROR, "TB375FC: UEPL-LZMA 0x%lx decoded %u bytes (FAT %lu bytes)\n",
          TB375FC_PLANB_BASE, HeaderSize, FatSize));
  return EFI_SUCCESS;
}

/**
  Locate the payload FAT volume and publish it.

  @param[in] ImageHandle  Standard entry parameter.
  @param[in] SystemTable  Standard entry parameter.

  @retval EFI_SUCCESS    A volume was published.
  @retval EFI_NOT_FOUND  No FAT volume labelled TB375FC is in DRAM.
**/
EFI_STATUS
EFIAPI
Tb375fcRamDiskEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Beacon;
  UINT64      Size;

  /*
    The payload only ever appears in the window the board config and the vendor
    boot image name. Scanning mapped RAM for it was tried on 2026-12-07 and the
    sweep takes a translation fault at 0x487C7FFC even after filtering the UEFI
    memory map, so it is gone: if the volume is not here, the bootloader did not
    load the boot ramdisk and the image header has to change instead.
  */

  //
  // Kick TOPRGU immediately and arm a bounded periodic timer (5 s period,
  // auto-stops after ~180 s) so DXE, menu navigation, and DarwinBoot kernel
  // loading do not hit LK's ~30 s watchdog while real hangs still reset.
  //
  PetToprguWatchdog ();
  mWdtPetTicks = 0;
  mWdtPetEvent = NULL;
  Beacon       = NULL;
  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  Tb375fcWdtPetCallback,
                  NULL,
                  &mWdtPetEvent
                  );
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (
                    mWdtPetEvent,
                    TimerPeriodic,
                    TB375FC_WDT_PET_PERIOD_100NS
                    );
    if (EFI_ERROR (Status)) {
      gBS->CloseEvent (mWdtPetEvent);
      mWdtPetEvent = NULL;
    }
  } else {
    mWdtPetEvent = NULL;
  }

  DEBUG ((DEBUG_ERROR, "TB375FC: TOPRGU pet timer -> %r\n", Status));

  //
  // Register the bring-up beacon first: it must survive whatever the payload
  // does later, and it works even when the volume is missing.
  //
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  Tb375fcExitBootBeacon,
                  NULL,
                  &mExitBootServicesGuid,
                  &Beacon
                  );
  if (EFI_ERROR (Status)) {
    Beacon = NULL;
  }

  DEBUG ((DEBUG_ERROR, "TB375FC: exit-boot beacon -> %r\n", Status));

  //
  // Transport first: a UEPL-LZMA container behind the FD is decoded into the
  // 256 MiB window at 0xC0000000 before the FAT is published.
  //
  if (*(CONST UINT32 *)(UINTN)TB375FC_PLANB_BASE == TB375FC_UEPL_MAGIC) {
    Status = DecodeUeplContainer ();
    if (!EFI_ERROR (Status)) {
      if (IsPayloadFat ((UINTN)TB375FC_RAMDISK_BASE, TB375FC_UEPL_MAX_FAT, &Size)) {
        DEBUG ((DEBUG_ERROR, "TB375FC: UEPL-LZMA payload FAT volume at 0x%lx (%lu bytes)\n", TB375FC_RAMDISK_BASE, Size));
        Status = Publish (TB375FC_RAMDISK_BASE, Size);
        if (!EFI_ERROR (Status)) {
          return Status;
        }

        goto Fail;
      }

      DEBUG ((DEBUG_ERROR, "TB375FC: decoded UEPL payload at 0x%lx has no TB375FC FAT volume\n", TB375FC_RAMDISK_BASE));
      Status = EFI_COMPROMISED_DATA;
    } else {
      DEBUG ((DEBUG_ERROR, "TB375FC: UEPL container at 0x%lx rejected: %r\n", TB375FC_PLANB_BASE, Status));
    }

    //
    // Scrub sector 0 at the UEPL destination and fail closed: never fall
    // through to publish a partially decoded or CRC-failed volume.
    //
    ZeroMem ((VOID *)(UINTN)TB375FC_RAMDISK_BASE, TB375FC_BLOCK_SIZE);
    goto Fail;
  }

  if (IsPayloadFat ((UINTN)TB375FC_PLANB_BASE, TB375FC_UEPL_CONTAINER_MAX, &Size)) {
    DEBUG ((DEBUG_ERROR, "TB375FC: Plan B payload FAT volume at 0x%lx (%lu bytes)\n", TB375FC_PLANB_BASE, Size));
    Status = Publish (TB375FC_PLANB_BASE, Size);
    if (!EFI_ERROR (Status)) {
      return Status;
    }

    goto Fail;
  }

  if (IsPayloadFat ((UINTN)TB375FC_RAMDISK_BASE, TB375FC_UEPL_MAX_FAT, &Size)) {
    DEBUG ((DEBUG_ERROR, "TB375FC: UEPL payload FAT volume at 0x%lx (%lu bytes)\n", TB375FC_RAMDISK_BASE, Size));
    Status = Publish (TB375FC_RAMDISK_BASE, Size);
    if (!EFI_ERROR (Status)) {
      return Status;
    }

    goto Fail;
  }

  DEBUG ((DEBUG_ERROR, "TB375FC: no payload FAT volume at 0x%lx or 0x%lx\n", TB375FC_PLANB_BASE, TB375FC_RAMDISK_BASE));
  Status = EFI_NOT_FOUND;

Fail:
  if (mWdtPetEvent != NULL) {
    gBS->SetTimer (mWdtPetEvent, TimerCancel, 0);
    gBS->CloseEvent (mWdtPetEvent);
    mWdtPetEvent = NULL;
  }

  if (Beacon != NULL) {
    gBS->CloseEvent (Beacon);
    Beacon = NULL;
  }

  return Status;
}
