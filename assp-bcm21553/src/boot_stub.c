/*
 * Boot stub: first native payload, entered like a Linux zImage.
 * Implements bring-up steps 1..5 of docs/native/assp.md, records each
 * stage in a scratch-RAM breadcrumb and on UART-A, then soft-resets into
 * recovery so the result can be read back over adb without a serial
 * cable:
 *
 *   1. UART-A "hello" (bounded; a gated UART clock cannot hang us)
 *   2. MMU stays off for this stub (identity map is implicit)
 *   3. INTC: enable UARTA + GPT1 + LCD_TEAR (CPSR IRQs stay masked)
 *   4. GPT channel 1 at ~1 kHz, verified by polling its ISR bit
 *   5. LCDC test bars (red / green / blue / white)
 *   6. Hold the bars ~5 s, then reboot into recovery (CWM)
 *
 * Build with -DBOOTSTUB_NO_RESET to stay in a heartbeat loop instead.
 * Nothing here touches NAND/OneNAND, the PMU or the modem.
 */

#include "bcm21553.h"

#define GPT_CHECK_POLLS  20000000u  /* bound for the 1 s tick check */
#define HOLD_TICKS       5000u      /* ~5 s with the bars on screen */
#define HOLD_POLLS       60000000u  /* bound if the GPT is dead */

/* totoro_init() is supplied by the variant; weak so the ASSP links alone. */
void __attribute__((weak)) totoro_init(void)
{
}

static uint32_t read_cpsr(void)
{
    uint32_t v;
    __asm__ volatile("mrs %0, cpsr" : "=r"(v));
    return v;
}

static uint32_t read_sctlr(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    return v;
}

static void stage(uint32_t s)
{
    bcm_crumb(CRUMB_STAGE, s);
    bcm_crumb(CRUMB_FLAGS, bcm_diag_flags);
}

void bcm_boot_main(uint32_t machine, uint32_t atags)
{
    uint32_t ticks;

    bcm_crumb_clear();
    bcm_crumb(CRUMB_MACHINE, machine);
    bcm_crumb(CRUMB_ATAGS, atags);
    bcm_crumb(CRUMB_CPSR, read_cpsr());
    bcm_crumb(CRUMB_SCTLR, read_sctlr());
    bcm_crumb(CRUMB_UART_LSR, bcm_uart_lsr());
    bcm_crumb(CRUMB_LCDC_CR, bcm_lcdc_cr());
    bcm_crumb(CRUMB_LCDC_STATUS, bcm_lcdc_status());
    stage(STAGE_ENTRY);

    bcm_crumb(CRUMB_UART_DIV, bcm_uart_power_up());
    bcm_crumb(CRUMB_UART_UCR, *bcm_reg(BCM21553_UART_A_BASE, 0x100u));
    bcm_crumb(CRUMB_UART_LSR_UP, bcm_uart_lsr());

    bcm_uart_hello();
    bcm_uart_puts("machine ");
    bcm_uart_puthex(machine);
    bcm_uart_puts(" atags ");
    bcm_uart_puthex(atags);
    bcm_uart_puts("\n");
    stage(STAGE_UART);

    totoro_init();
    bcm_uart_puts("variant ok\n");
    stage(STAGE_VARIANT);

    bcm_intc_enable(IRQ_UARTA);
    bcm_intc_enable(IRQ_GPT1);
    bcm_intc_enable(IRQ_LCD_TEAR);
    bcm_uart_puts("intc ok\n");
    stage(STAGE_INTC);

    bcm_gpt_start_1khz();
    ticks = bcm_gpt_wait_ticks(1024u, GPT_CHECK_POLLS);
    bcm_crumb(CRUMB_TICKS, ticks);
    bcm_crumb(CRUMB_GPT_CSR,
              *bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(GPT_TICK_CHANNEL)));
    if (ticks < 1024u) {
        bcm_diag_flags |= DIAG_GPT_TIMEOUT;
    }
    bcm_uart_puts(ticks >= 1024u ? "gpt ok\n" : "gpt TIMEOUT\n");
    stage(STAGE_GPT);

    bcm_lcdc_test_bars();
    bcm_crumb(CRUMB_LCDC_CR, bcm_lcdc_cr());
    bcm_crumb(CRUMB_LCDC_STATUS, bcm_lcdc_status());
    bcm_uart_puts((bcm_diag_flags & DIAG_LCDC_TIMEOUT) ? "lcdc TIMEOUT\n"
                                                       : "lcdc ok\n");
    stage(STAGE_LCDC);

#ifdef BOOTSTUB_NO_RESET
    for (ticks = 0;;) {
        ticks += (uint32_t)bcm_gpt_poll_tick();
        if (ticks >= 1024u) {
            ticks = 0;
            bcm_uart_putc('.');
        }
    }
#else
    bcm_gpt_wait_ticks(HOLD_TICKS, HOLD_POLLS);
    stage(STAGE_HOLD_DONE);
    bcm_uart_puts("reset -> recovery\n");
    bcm_soft_reset(REBOOT_MODE_RECOVERY);
#endif
}
