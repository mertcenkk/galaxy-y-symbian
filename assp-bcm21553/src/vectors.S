/*
 * ARM exception vectors and entry stubs for the native boot stub.
 *
 * ARM1136 (ARMv6, no Security Extensions) has no VBAR: vectors live at
 * 0x00000000 or, with SCTLR.V, at 0xFFFF0000. Address 0 is OneNAND /
 * boot ROM on the BCM21553, so mmu.c maps VA 0xFFF00000 onto a DRAM
 * section and bcm_vectors_install() copies this table to VA 0xFFFF0000.
 *
 * The table is position-independent (ldr pc, [pc, #24] + absolute
 * literals), so it works after the copy.
 *
 * Original code (MIT).
 */

    .section .text, "ax"
    .arm

    .global bcm_vector_table
    .global bcm_vector_table_end
    .align  5
bcm_vector_table:
    ldr     pc, v_reset
    ldr     pc, v_undef
    ldr     pc, v_svc
    ldr     pc, v_pabt
    ldr     pc, v_dabt
    ldr     pc, v_unused
    ldr     pc, v_irq
    ldr     pc, v_fiq
v_reset:  .word exc_reset
v_undef:  .word exc_undef
v_svc:    .word exc_svc
v_pabt:   .word exc_pabt
v_dabt:   .word exc_dabt
v_unused: .word exc_unused
v_irq:    .word exc_irq
v_fiq:    .word exc_fiq
bcm_vector_table_end:

/*
 * Fatal exceptions: record (type, lr, spsr) in the breadcrumb via
 * bcm_fatal_exception(), which then soft-resets into recovery. Each mode
 * has its own stack (set in bcm_mode_stacks_init) so this is safe even
 * if the SVC stack is corrupt.
 */
    .macro FATAL type, adjust
    sub     lr, lr, #\adjust
    mov     r0, #\type
    mov     r1, lr
    mrs     r2, spsr
    b       bcm_fatal_exception
    .endm

exc_reset:  FATAL 0, 0
exc_undef:  FATAL 1, 4
exc_pabt:   FATAL 3, 4
exc_dabt:   FATAL 4, 8
exc_unused: FATAL 5, 0
exc_fiq:    FATAL 7, 4

/*
 * SVC: r0..r3 pass through to bcm_svc_handler(number, r0, r1); the C
 * return value comes back in r0. Entered from SVC mode in the test, so
 * the caller must treat lr as clobbered (see bcm_svc_call).
 */
exc_svc:
    stmfd   sp!, {r1-r3, r12, lr}
    mrs     r12, spsr
    tst     r12, #0x20              /* Thumb caller? */
    ldrneh  r12, [lr, #-2]
    bicne   r12, r12, #0xFF00
    ldreq   r12, [lr, #-4]
    biceq   r12, r12, #0xFF000000
    mov     r2, r1
    mov     r1, r0
    mov     r0, r12
    bl      bcm_svc_handler
    ldmfd   sp!, {r1-r3, r12, pc}^

/* IRQ: save the AAPCS caller-saved set, dispatch in C, return. */
exc_irq:
    sub     lr, lr, #4
    stmfd   sp!, {r0-r3, r12, lr}
    bl      bcm_irq_dispatch
    ldmfd   sp!, {r0-r3, r12, pc}^

/*
 * Give IRQ/ABT/UND/FIQ modes their own stacks, then return to SVC.
 * r0 = top of a region with 4 x 1 KiB stacks below it.
 */
    .global bcm_mode_stacks_init
bcm_mode_stacks_init:
    mrs     r1, cpsr
    msr     cpsr_c, #0xD2           /* IRQ, I+F masked */
    mov     sp, r0
    sub     r0, r0, #0x400
    msr     cpsr_c, #0xD7           /* ABT */
    mov     sp, r0
    sub     r0, r0, #0x400
    msr     cpsr_c, #0xDB           /* UND */
    mov     sp, r0
    sub     r0, r0, #0x400
    msr     cpsr_c, #0xD1           /* FIQ */
    mov     sp, r0
    msr     cpsr_c, r1              /* back to SVC, original masks */
    bx      lr

    .global bcm_irq_enable
bcm_irq_enable:
    cpsie   i
    bx      lr

    .global bcm_irq_disable
bcm_irq_disable:
    cpsid   i
    bx      lr

/*
 * void bcm_chain_jump(uint32_t rom_phys): hand the CPU to a Symbian ROM's
 * bootstrap the way a reset would: SVC, IRQ/FIQ masked, MMU, caches and
 * high vectors off, TLBs and caches invalidated. We run identity-mapped
 * (Linux's kexec map or our own), so clearing SCTLR.M keeps executing
 * the next instruction at the same address. With the D-cache possibly on
 * (our own stub may have enabled it), clean it first.
 */
    .global bcm_chain_jump
bcm_chain_jump:
    cpsid   if
    mov     r4, r0
    mov     r0, #0
    mcr     p15, 0, r0, c7, c14, 0      /* clean + invalidate entire D-cache */
    mcr     p15, 0, r0, c7, c10, 4      /* drain write buffer */
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #0x0005             /* M, C */
    bic     r1, r1, #0x1000             /* I */
    bic     r1, r1, #0x2000             /* V: low vectors, as at reset */
    mcr     p15, 0, r1, c1, c0, 0
    mcr     p15, 0, r0, c7, c5, 4       /* prefetch flush */
    mcr     p15, 0, r0, c7, c7, 0       /* invalidate I + D caches */
    mcr     p15, 0, r0, c8, c7, 0       /* invalidate TLBs */
    mcr     p15, 0, r0, c7, c5, 6       /* flush BTAC */
    mcr     p15, 0, r0, c7, c10, 4      /* drain write buffer */
    mov     r1, #0
    mov     r2, #0
    mov     r3, #0
    bx      r4

/* uint32_t bcm_svc_call(uint32_t a, uint32_t b): issues "svc #0x42". */
    .global bcm_svc_call
bcm_svc_call:
    stmfd   sp!, {lr}               /* svc from SVC mode overwrites lr */
    svc     #0x42
    ldmfd   sp!, {pc}
