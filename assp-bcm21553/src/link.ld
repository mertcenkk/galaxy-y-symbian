/*
 * Linker script for the native boot stub.
 *
 * LOAD_BASE must match where the CWM/Odin flow places the payload; see
 * docs/boot/cwm-odin.md. 0x40000000 is a common ARM11 DRAM window for this
 * SoC family and is a placeholder until the DRAM base is confirmed from
 * linux-ref/kernel (mach/memory.h).
 */

ENTRY(_start)

SECTIONS
{
    . = 0x40000000;

    .text : {
        KEEP(*(.text.boot))
        *(.text*)
    }

    .rodata : { *(.rodata*) }

    .data : { *(.data*) }

    .bss : {
        *(.bss*)
        *(COMMON)
    }
}
