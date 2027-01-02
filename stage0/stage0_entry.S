/*
  TB375FC Stage 0 entry stub.

  Entered with "b stage0" from byte 0 of the inflated kernel stream, i.e.
  with the register state LK hands to a kernel:

      x0        LK device tree (tags_addr 0x47c80000 on this board)
      x1..x3    LK scratch
      sp        LK stack
      EL        whatever LK runs at (EL1 behind GenieZone, or EL2)
      MMU       off

  Everything LK put in a register is saved before anything else happens and
  restored on both exit paths, so the stock kernel sees exactly the handoff LK
  would have given it - only the bytes at kernel_addr differ (they are the
  unmodified stock Image again).

  The Android copy runs from this blob, which the packer places above the
  destination window (destination 0x40000000..0x42250000 for the 091 Image,
  Stage 0 at >= 0x42839000 for the current payload), so no relocation of the
  copy loop is needed here - unlike BootShim, whose copy overlaps itself.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

/* Offsets of struct stage0_plan (stage0.h; static-asserted in stage0_main.c). */
.equ PLAN_TARGET,        0
.equ PLAN_SRC,           8
.equ PLAN_SIZE,          16
.equ PLAN_IMAGE_SIZE,    24
.equ PLAN_ENTRY,         32
.equ PLAN_SHIM_ENTRY,    40
.equ PLAN_SHIM_PAYLOAD,  48

/* Offsets of struct stage0_ctx (defined at the end of this file). */
.equ CTX_X0,      0
.equ CTX_X1,      8
.equ CTX_X2,      16
.equ CTX_X3,      24
.equ CTX_SP,      32
.equ CTX_DAIF,    40
.equ CTX_EL,      48
.equ CTX_SCTLR,   56
.equ CTX_SIZE,    64

  .section .text.entry, "ax"
  .global _stage0_entry
  .type   _stage0_entry, %function
_stage0_entry:
  /*
    LK just inflated this stream into memory; make sure the instruction
    stream we are about to execute is the one that landed there.
  */
  ic    iallu
  dsb   sy
  isb

  adr   x9, stage0_ctx

  /* Zero .bss first: the context save below lives in it. */
  adr   x10, stage0_bss_start
  adr   x11, stage0_bss_end
  mov   x12, #0
1:
  cmp   x10, x11
  b.hs  2f
  str   x12, [x10], #8
  b     1b
2:

  /* Save the LK handoff. */
  stp   x0, x1, [x9, #CTX_X0]
  stp   x2, x3, [x9, #CTX_X2]
  mov   x10, sp
  str   x10, [x9, #CTX_SP]
  mrs   x10, daif
  str   x10, [x9, #CTX_DAIF]
  mrs   x10, CurrentEL
  str   x10, [x9, #CTX_EL]
  mrs   x10, sctlr_el1
  str   x10, [x9, #CTX_SCTLR]

  /* Our own stack, inside the reserved Stage 0 slot. */
  adr   x10, stage0_stack_top
  mov   sp, x10
  mov   x29, #0
  mov   x30, #0

  bl    stage0_main

  adr   x13, g_stage0_plan
  ldr   w10, [x13, #PLAN_TARGET]
  cmp   w10, #1                  /* STAGE0_TARGET_UEFI */
  b.eq  _enter_shim
  /*
    Android, fastboot (the reset did not happen) and every unexpected value
    end up on the Android path: a wrong menu choice must never strand the
    device without a booting system.
  */
  b     _chain_android

_enter_shim:
  /*
    BootShim is entered at _Start (FD_BASE + 0x40) with x1 = the source of the
    firmware volume.  Entering at FD_BASE would re-run the patched code0 and
    come back here, which is why the entry offset is part of the metadata.
  */
  ldr   x12, [x13, #PLAN_SHIM_PAYLOAD]
  ldr   x11, [x13, #PLAN_SHIM_ENTRY]
  adr   x9, stage0_ctx
  ldr   x10, [x9, #CTX_SP]
  mov   sp, x10
  ldr   x10, [x9, #CTX_DAIF]
  msr   daif, x10
  ldp   x0, x1, [x9, #CTX_X0]
  ldp   x2, x3, [x9, #CTX_X2]
  mov   x1, x12                  /* FD source for BootShim */
  br    x11

_chain_android:
  ldr   x1, [x13, #PLAN_SRC]     /* source cursor          */
  ldr   x2, [x13, #PLAN_SIZE]    /* bytes to copy          */
  ldr   x3, [x13, #PLAN_ENTRY]   /* destination base       */
  ldr   x6, [x13, #PLAN_IMAGE_SIZE]

  /*
    Forward copy, 16 bytes at a time.  The destination is below the source and
    the packer refuses to build an image whose two windows overlap, so a
    forward copy never destroys bytes it has not read yet.
  */
  mov   x4, x3                    /* destination cursor */
  mov   x5, x2                    /* bytes left         */
3:
  cmp   x5, #16
  b.lo  4f
  ldp   x10, x11, [x1], #16
  stp   x10, x11, [x4], #16
  sub   x5, x5, #16
  b     3b
4:
  cbz   x5, 6f
5:
  ldrb  w10, [x1], #1
  strb  w10, [x4], #1
  subs  x5, x5, #1
  b.ne  5b
6:
  /*
    The stock ARM64 header's image_size is larger than the inflated stream
    (0x2250000 vs 0x21A7A00 on 091).  LK leaves whatever was in memory behind
    the image; here that would be our own stream, so clear up to image_size.
    Align x4 to 8 bytes first so word stores never fault with MMU off.
  */
  add   x12, x3, x6               /* end of the image_size window */
  mov   x10, #0
7:
  cmp   x4, x12
  b.hs  10f
  tst   x4, #7
  b.eq  8f
  strb  w10, [x4], #1
  b     7b
8:
  sub   x11, x12, x4
  cmp   x11, #8
  b.lo  9f
  str   x10, [x4], #8
  b     8b
9:
  cmp   x4, x12
  b.hs  10f
  strb  w10, [x4], #1
  b     9b
10:

  /* Publish the copy, then the instruction stream. */
  dsb   sy
  mrs   x9, ctr_el0
  ubfx  x9, x9, #16, #4           /* DminLine */
  mov   x10, #4
  lsl   x9, x10, x9               /* line size in bytes */
  sub   x10, x9, #1
  bic   x11, x3, x10
11:
  dc    civac, x11
  add   x11, x11, x9
  cmp   x11, x12
  b.lo  11b
  dsb   sy
  ic    iallu
  dsb   sy
  isb

  /* Restore the LK handoff and jump to the stock entry. */
  adr   x9, stage0_ctx
  ldp   x0, x1, [x9, #CTX_X0]
  ldp   x2, x3, [x9, #CTX_X2]
  ldr   x10, [x9, #CTX_SP]
  mov   sp, x10
  ldr   x10, [x9, #CTX_DAIF]
  msr   daif, x10
  ldr   x11, [x13, #PLAN_ENTRY]
  br    x11

  .size _stage0_entry, . - _stage0_entry

  .section .bss.stage0, "aw", %nobits
  .balign 8
  .global stage0_ctx
stage0_ctx:
  .space CTX_SIZE
