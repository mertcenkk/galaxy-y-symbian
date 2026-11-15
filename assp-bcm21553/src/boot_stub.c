/*
 * Boot stub: first native payload after the Linux zImage wrapper hands
 * over. Implements bring-up steps 1..5 of docs/native/assp.md:
 *
 *   1. UART-A "hello"
 *   2. (MMU identity map is implicit: MMU stays off for this stub)
 *   3. INTC: enable UARTA + GPT1 + LCD_TEAR
 *   4. GPT1 1 kHz tick
 *   5. LCDC test bars
 *
 * The nanokernel scheduler and interrupt dispatch replace the idle loop
 * in a later milestone.
 */

#include "bcm21553.h"

/* totoro_init() is supplied by the variant; weak so the ASSP links alone. */
void __attribute__((weak)) totoro_init(void)
{
}

void bcm_boot_main(void)
{
    totoro_init();

    bcm_uart_hello();

    bcm_intc_enable(IRQ_UARTA);
    bcm_intc_enable(IRQ_GPT1);
    bcm_intc_enable(IRQ_LCD_TEAR);

    bcm_gpt_start_1khz();
    bcm_lcdc_test_bars();

    for (;;) {
        /* Idle: the EKA2 nanokernel tick / console loop lands here. */
    }
}
