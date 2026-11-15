/*
 * Boot stub: first native payload, entered like a Linux zImage.
 * Implements bring-up steps 1..5 of docs/native/assp.md and reports each
 * step on UART-A so a serial log shows exactly how far it got:
 *
 *   1. UART-A "hello" (+ machine type / ATAG pointer from the bootloader)
 *   2. MMU stays off for this stub (identity map is implicit)
 *   3. INTC: enable UARTA + GPT1 + LCD_TEAR (CPSR IRQs stay masked)
 *   4. GPT channel 1 at ~1 kHz, verified by polling its ISR bit
 *   5. LCDC test bars (red / green / blue / white)
 *
 * Then a heartbeat '.' is printed every 1024 ticks (~1 s). The nanokernel
 * scheduler and interrupt vectors replace this loop in a later milestone.
 *
 * Nothing here touches NAND/OneNAND, the PMU or the modem.
 */

#include "bcm21553.h"

/* totoro_init() is supplied by the variant; weak so the ASSP links alone. */
void __attribute__((weak)) totoro_init(void)
{
}

void bcm_boot_main(uint32_t machine, uint32_t atags)
{
    unsigned ticks = 0;

    /* UART first: if anything below hangs, the log shows where. */
    bcm_uart_hello();
    bcm_uart_puts("machine ");
    bcm_uart_puthex(machine);
    bcm_uart_puts(" atags ");
    bcm_uart_puthex(atags);
    bcm_uart_puts("\n");

    totoro_init();
    bcm_uart_puts("variant ok\n");

    bcm_intc_enable(IRQ_UARTA);
    bcm_intc_enable(IRQ_GPT1);
    bcm_intc_enable(IRQ_LCD_TEAR);
    bcm_uart_puts("intc ok\n");

    bcm_gpt_start_1khz();
    while (ticks < 1024u) {
        ticks += (unsigned)bcm_gpt_poll_tick();
    }
    bcm_uart_puts("gpt ok\n");

    bcm_lcdc_test_bars();
    bcm_uart_puts("lcdc ok\n");

    for (ticks = 0;;) {
        ticks += (unsigned)bcm_gpt_poll_tick();
        if (ticks >= 1024u) {
            ticks = 0;
            bcm_uart_putc('.');
        }
    }
}
