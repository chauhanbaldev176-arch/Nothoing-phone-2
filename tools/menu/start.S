// SPDX-License-Identifier: BSD-2-Clause-Patent
// Linux arm64 image header, entry, exits. build.py fills in the image size.
    .section .head, "ax"
    .globl image_start
image_start:
    b       start
    .long   0
    .quad   0                       // load at the start of a 2 MiB block
    .quad   0                       // size, by build.py
    .quad   0xa                     // little endian, 4 KiB pages, any place
    .quad   0, 0, 0
    .ascii  "ARMd"
    .long   0

start:
    adr     x9, entry
    stp     x0, x1, [x9]
    stp     x2, x3, [x9, #16]
    msr     daifset, #15
    adrp    x10, stack_top
    add     x10, x10, :lo12:stack_top
    mov     sp, x10
    bl      caches
    // MMU or data cache on is not how a kernel is entered: leave everything to Android.
    ldr     x11, [x9, #32]
    mov     x12, #5
    tst     x11, x12
    b.ne    fault
    b       menu

// Instruction cache on and our own exception table, for whichever level the loader starts kernels at.
caches:
    adr     x9, entry
    adrp    x13, vectors
    add     x13, x13, :lo12:vectors
    mrs     x12, CurrentEL
    cmp     x12, #8
    b.eq    2f
    mrs     x11, sctlr_el1
    str     x11, [x9, #32]
    msr     vbar_el1, x13
    ic      iallu
    dsb     sy
    isb
    orr     x11, x11, #0x1000
    msr     sctlr_el1, x11
    isb
    ret
2:  mrs     x11, sctlr_el2
    str     x11, [x9, #32]
    msr     vbar_el2, x13
    ic      iallu
    dsb     sy
    isb
    orr     x11, x11, #0x1000
    msr     sctlr_el2, x11
    isb
    ret

    .globl leave
leave:                              // x0-x3 as given, pc in x4, SCTLR as it came
    adr     x9, entry
    ldr     x11, [x9, #32]
    dsb     sy
    mrs     x12, CurrentEL
    cmp     x12, #8
    b.eq    1f
    msr     sctlr_el1, x11
    b       3f
1:  msr     sctlr_el2, x11
3:  ic      iallu
    dsb     sy
    isb
    br      x4

    .globl moved
moved:                              // into the copy, with its own stack and exception table
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    adr     x9, 1f
    add     x9, x9, x0
    br      x9
1:  adrp    x10, stack_top
    add     x10, x10, :lo12:stack_top
    mov     sp, x10
    adrp    x13, vectors
    add     x13, x13, :lo12:vectors
    mrs     x12, CurrentEL
    cmp     x12, #8
    b.eq    2f
    msr     vbar_el1, x13
    b       3f
2:  msr     vbar_el2, x13
3:  isb
    b       ios

    .balign 2048
vectors:
    .rept   16
    adrp    x10, stack_top
    add     x10, x10, :lo12:stack_top
    mov     sp, x10
    b       fault
    .balign 128
    .endr

    .data
    .balign 16
    .globl entry
entry:
    .quad   0, 0, 0, 0, 0           // x0-x3, SCTLR
    .bss
    .balign 16
    .skip   0x4000
stack_top:
