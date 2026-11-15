/*
 * Minimal ARM1136 bare-metal entry.
 *
 * Entered by the PBL/zImage wrapper with MMU off and the core in SVC
 * mode. We set a temporary stack from BSS and call the C boot stub.
 */

    .section .text.boot
    .global _start
    .type   _start, %function
_start:
    ldr     sp, =_stack_top
    bl      bcm_boot_main
1:  b       1b
    .size   _start, . - _start

    .section .bss
    .align  3
    .space  0x4000
_stack_top:
