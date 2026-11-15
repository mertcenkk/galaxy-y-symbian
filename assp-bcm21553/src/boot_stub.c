/*
 * Boot stub: first native payload, entered like a Linux zImage.
 * Implements bring-up steps 1..5 of docs/native/assp.md, records each
 * stage in a scratch-RAM breadcrumb and on UART-A, then soft-resets into
 * recovery so the result can be read back over adb without a serial
 * cable:
 *
 *   1. UART-A power-up and "hello" (bounded waits)
 *   3. INTC: mask and clear everything, enable GPT1 only
 *   4. GPT channel 1 at ~1 kHz, verified by polling its ISR bit
 *   5. LCDC test bars (red / green / blue / white)
 *   2. MMU on (identity map, Strongly Ordered I/O, high vectors -> DRAM)
 *      and exception vectors with per-mode stacks; SVC round trip
 *   4b. IRQ-driven tick: GPT1 -> INTC -> IRQ vector, 1024 ticks
 *   6. Hold the bars ~5 s on the IRQ tick, then reboot into recovery
 *
 * Any undefined instruction or abort records type/lr/fsr/far in the
 * breadcrumb and soft-resets into recovery too (bcm_fatal_exception).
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

    /* Linux (under kexec) or the bootloader leaves sources enabled:
     * mask and clear everything, then enable only the tick. UART and
     * LCD_TEAR get their handlers in a later milestone. */
    bcm_intc_mask_all();
    bcm_intc_enable(IRQ_GPT1);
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

    /* Step 2: MMU (identity map + high vectors), caches still off. */
    bcm_crumb(CRUMB_SCTLR_MMU, bcm_mmu_enable());
    bcm_uart_puts("mmu ok\n");
    stage(STAGE_MMU);

    bcm_vectors_install();
    bcm_uart_puts("vectors ok\n");
    stage(STAGE_VECTORS);

    /* Exception round trip through the new table. */
    ticks = bcm_svc_call(0x1234u, 0x1111u);
    bcm_crumb(CRUMB_SVC_RESULT, ticks);
    if (ticks != ((0x42u << 16) ^ 0x2345u)) {
        bcm_diag_flags |= DIAG_SVC_MISMATCH;
    }
    bcm_uart_puts("svc ok\n");
    stage(STAGE_SVC);

    /* Interrupt-driven tick: GPT1 -> INTC -> IRQ vector -> handler. */
    bcm_irq_ticks = 0;
    bcm_irq_enable();
    {
        uint32_t polls = 0;
        while (bcm_irq_ticks < 1024u && polls < GPT_CHECK_POLLS) {
            polls++;
        }
    }
    bcm_crumb(CRUMB_IRQ_TICKS, bcm_irq_ticks);
    bcm_crumb(CRUMB_IRQ_COUNT, bcm_irq_count);
    bcm_crumb(CRUMB_IRQ_SPURIOUS, bcm_irq_spurious);
    if (bcm_irq_ticks < 1024u) {
        bcm_diag_flags |= DIAG_IRQ_TICK_TIMEOUT;
    }
    bcm_uart_puts(bcm_irq_ticks >= 1024u ? "irq tick ok\n" : "irq tick TIMEOUT\n");
    stage(STAGE_IRQ_TICK);

#ifdef BOOTSTUB_NO_RESET
    for (ticks = 0;;) {
        if (bcm_irq_ticks - ticks >= 1024u) {
            ticks = bcm_irq_ticks;
            bcm_uart_putc('.');
        }
    }
#else
    {
        uint32_t start = bcm_irq_ticks, polls = 0;
        while (bcm_irq_ticks - start < HOLD_TICKS && polls < HOLD_POLLS) {
            polls++;
        }
    }
    bcm_irq_disable();
    bcm_crumb(CRUMB_IRQ_TICKS, bcm_irq_ticks);
    bcm_crumb(CRUMB_IRQ_COUNT, bcm_irq_count);
    bcm_crumb(CRUMB_IRQ_SPURIOUS, bcm_irq_spurious);
    stage(STAGE_HOLD_DONE);
    bcm_uart_puts("reset -> recovery\n");
    bcm_soft_reset(REBOOT_MODE_RECOVERY);
#endif
}
