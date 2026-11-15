/*
 * Minimal ARM1136 bare-metal entry, shaped like a Linux zImage.
 *
 * Linux ARM boot protocol: entered in SVC mode, MMU off, D-cache off,
 * r0 = 0, r1 = machine type, r2 = ATAGs. The Samsung bootloader may load
 * the image anywhere in DRAM, so the first instructions are
 * position-independent: we copy ourselves to the link address
 * (zreladdr 0x81608000, see link.ld) if needed, clear BSS, set a stack
 * and call bcm_boot_main(machine, atags).
 */

    .section .text.boot, "ax"
    .arm
    .global _start
    .type   _start, %function
_start:
    /* zImage header (arch/arm/boot/compressed/head.S): 8 nops and a
     * branch, then magic at 0x24, start at 0x28, end at 0x2C. */
    .rept   8
    mov     r0, r0
    .endr
    b       1f
    .word   0x016F2818          /* zImage magic */
    .word   _start              /* absolute load/run address */
    .word   __image_end         /* end of the loadable image */

1:  mov     r4, r1              /* preserve machine type */
    mov     r5, r2              /* preserve ATAG pointer */

    /* Mask IRQ/FIQ, stay in SVC. */
    msr     cpsr_c, #0xD3

    /* Relocate to the link address if we were loaded elsewhere. */
    adr     r0, _start          /* where we actually run */
    ldr     r1, =_start         /* where we were linked */
    cmp     r0, r1
    beq     3f
    ldr     r2, =__image_end
    sub     r3, r2, r1          /* image size in bytes, word aligned */
    cmp     r1, r0
    bhi     2f
    /* dst < src: forward copy */
4:  ldr     r6, [r0], #4
    str     r6, [r1], #4
    subs    r3, r3, #4
    bgt     4b
    b       5f
    /* dst > src: backward copy, safe when the ranges overlap */
2:  add     r0, r0, r3
    add     r1, r1, r3
6:  ldr     r6, [r0, #-4]!
    str     r6, [r1, #-4]!
    subs    r3, r3, #4
    bgt     6b
5:  mov     r6, #0
    mcr     p15, 0, r6, c7, c10, 4  /* drain write buffer */
    mcr     p15, 0, r6, c7, c5, 0   /* invalidate entire I-cache */
    mcr     p15, 0, r6, c7, c5, 6   /* flush branch target cache */
    ldr     pc, =3f                 /* continue at the link address */

3:  /* Clear BSS (stack included). */
    ldr     r0, =__bss_start
    ldr     r1, =__bss_end
    mov     r2, #0
7:  cmp     r0, r1
    strlo   r2, [r0], #4
    blo     7b

    ldr     sp, =_stack_top
    mov     r0, r4
    mov     r1, r5
    bl      bcm_boot_main
8:  b       8b
    .size   _start, . - _start
    .ltorg

    .section .bss
    .align  3
    .space  0x4000
_stack_top:
