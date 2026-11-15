/*
 * Linker script for the native boot stub.
 *
 * Totoro DRAM starts at CONFIG_SDRAM_BASE_ADDR = 0x81600000 (every
 * bcm21553_totoro_*_defconfig and cyanogenmod_totoro_defconfig), and
 * mach-bcm215xx/Makefile.boot sets zreladdr = SDRAM base + 0x8000.
 * Memory below 0x81600000 is not given to Linux (modem/CP side), so
 * never link or write there. startup.S self-relocates to this address
 * if the bootloader loaded the image elsewhere.
 */

ENTRY(_start)

SECTIONS
{
    . = 0x81608000;

    .text : {
        KEEP(*(.text.boot))
        *(.text*)
    }

    .rodata : { *(.rodata*) }

    .data : { *(.data*) }

    . = ALIGN(4);
    __image_end = .;

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    }

    /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
