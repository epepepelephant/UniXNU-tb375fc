/*
  TB375FC Stage 0 link script.

  Stage 0 is position independent and linked at 0: the packer decides where it
  lands inside the inflated kernel stream (right behind the UEPL container), so
  every reference in the blob has to be PC relative.  build.sh fails the build
  when an object carries an absolute relocation.

  Layout inside the 64 KiB slot the packer reserves:

    0x000  entry stub        (LK branches here through the patched code0)
    0x400  metadata block    (patched by ci/make-bootimg-stage0.py)
    ...    .text / .rodata / .data
    ...    .bss + 8 KiB stack (zeroed by the entry stub)

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

ENTRY(_stage0_entry)

STAGE0_STACK_SIZE = 0x2000;

SECTIONS
{
  . = 0;

  .text.entry : {
    KEEP(*(.text.entry))
  }
  __stage0_entry_end = .;

  . = 0x400;
  .stage0.meta : {
    KEEP(*(.stage0.meta))
  }

  .text : {
    *(.text .text.*)
  }

  .rodata : {
    *(.rodata .rodata.*)
  }

  .data : {
    *(.data .data.*)
  }

  .data.rel.ro : {
    *(.data.rel.ro .data.rel.ro.*)
  }

  .got : {
    *(.got .got.*)
  }

  .rela.dyn : {
    *(.rela.dyn .rela.*)
  }

  . = ALIGN(16);
  __stage0_image_end = .;

  .bss (NOLOAD) : {
    stage0_bss_start = .;
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(16);
    stage0_stack_bottom = .;
    . += STAGE0_STACK_SIZE;
    stage0_stack_top = .;
    stage0_bss_end = .;
  }

  __stage0_slot_end = .;
}

ASSERT(__stage0_entry_end <= 0x400, "entry stub and metadata overlap")
ASSERT(__stage0_slot_end <= 0x10000, "stage0 does not fit its 64 KiB slot")
ASSERT(SIZEOF(.data.rel.ro) == 0, "stage0 must not contain .data.rel.ro")
ASSERT(SIZEOF(.got) == 0, "stage0 must not contain .got")
ASSERT(SIZEOF(.rela.dyn) == 0, "stage0 must not contain .rela.dyn")
