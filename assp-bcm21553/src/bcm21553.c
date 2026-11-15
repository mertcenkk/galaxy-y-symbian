/*
 * BCM21553 native ASSP support: UART hello, INTC, GPT tick, LCDC test bars.
 *
 * Original code (MIT). Register facts transcribed from the GPL Linux
 * mach-bcm215xx tree (hardware.h, irqs.h, reg_irq.h, reg_uart.h,
 * entry-macro.S, uncompress.h). See docs/hardware/bcm21553-totoro.md.
 *
 * This file mirrors the host MMIO models in s5360/ (uart.py, intc.py,
 * gpt.py, lcdc.py) so ``python -m unittest discover -s tests`` locks the
 * register behaviour before an ARM toolchain is involved.
 */

#include "bcm21553.h"

/*
 * Interrupt controller (INTC) at 0x08810000.
 * Three banks; the bank-2 stride is 0x80, not 0x100 (see reg_irq.h):
 *   IMR  (mask / enable)  0x000  0x100  0x180
 *   ISR  (raw status)     0x004  0x104  0x184
 *   IMSR (masked status)  0x00C  0x10C  0x18C   (read-only)
 * A set IMR bit enables that source; IMSR = ISR & IMR.
 */
#define INTC_IMR0  0x000u
#define INTC_IMR1  0x100u
#define INTC_IMR2  0x180u
#define INTC_ICCR  0x024u

static const uint32_t INTC_IMR[3] = { INTC_IMR0, INTC_IMR1, INTC_IMR2 };

/*
 * UART-A is an 8250 with a 4-byte register stride (UART_SHIFT = 2).
 * THR = index 0, LSR = index 5 (5 << 2 == 0x14). See reg_uart.h /
 * uncompress.h. LSR_THRE is the standard 0x20 bit.
 */
#define UART_THR      0x000u
#define UART_LSR      0x014u
#define UART_LSR_THRE 0x20u

/*
 * GPT1 channel registers. These match s5360/gpt.py; the exact byte
 * offsets must be re-confirmed against the Linux timer driver in
 * linux-ref/kernel before silicon (the mach include tree does not ship a
 * reg_gpt.h header).
 */
#define GPT_CTRL      0x00u
#define GPT_LOAD      0x04u
#define GPT_COUNT     0x08u
#define GPT_CTRL_EN   0x01u
#define GPT_CTRL_IRQ  0x02u
#define GPT_CTRL_PER  0x04u

/* GPT is clocked from the 32 kHz slow clock; 1 kHz tick -> load 32. */
#define GPT_TICK_HZ   1000u
#define GPT_CLK_HZ    32768u

/*
 * LCDC registers. Match s5360/lcdc.py; confirm against the Linux LCD
 * driver in linux-ref/kernel (reg_lcdc.h is not shipped in mach include).
 */
#define LCDC_CTRL     0x00u
#define LCDC_LIST     0x08u
#define LCDC_STATUS   0x0Cu
#define LCDC_CTRL_EN  0x01u
#define LCDC_CTRL_TE  0x02u

/* Test pattern target: scratch RAM (see hardware.h). */
#define TESTBARS_BUF  0x28000000u

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off)
{
    /* MMU-off identity map; ASSP must keep the I/O window 1:1. */
    return (volatile uint32_t *)(phys + off);
}

void bcm_uart_hello(void)
{
    volatile uint32_t *thr = bcm_reg(BCM21553_UART_A_BASE, UART_THR);
    volatile uint32_t *lsr = bcm_reg(BCM21553_UART_A_BASE, UART_LSR);
    const char *s = "totoro eka2\r\n";

    while (*s) {
        while (!(*lsr & UART_LSR_THRE)) {
            /* spin until the transmit holding register drains */
        }
        *thr = (uint32_t)(unsigned char)*s++;
    }
}

void bcm_intc_enable(unsigned irq)
{
    unsigned bank = irq / 32u;
    unsigned bit = irq % 32u;

    if (bank >= 3u) {
        /* IRQs 96..159 are GPIO-muxed and handled in the variant layer. */
        return;
    }
    *bcm_reg(BCM21553_INTC_BASE, INTC_IMR[bank]) |= (1u << bit);
}

void bcm_gpt_start_1khz(void)
{
    volatile uint32_t *load = bcm_reg(BCM21553_GPTIMER_BASE, GPT_LOAD);
    volatile uint32_t *ctrl = bcm_reg(BCM21553_GPTIMER_BASE, GPT_CTRL);

    *load = GPT_CLK_HZ / GPT_TICK_HZ;                 /* 32 */
    *ctrl = GPT_CTRL_EN | GPT_CTRL_IRQ | GPT_CTRL_PER; /* periodic + IRQ */
}

static void lcdc_test_bars_rgb565(void)
{
    /* 4 vertical colour bands, RGB565, 240x320 (153600 bytes). */
    volatile uint16_t *fb = (volatile uint16_t *)TESTBARS_BUF;
    const uint16_t colours[4] = { 0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu };
    unsigned band = SCREEN_W / 4u;
    unsigned x, y;

    for (y = 0; y < SCREEN_H; y++) {
        for (x = 0; x < SCREEN_W; x++) {
            unsigned c = x / (band ? band : 1u);
            if (c > 3u) {
                c = 3u;
            }
            fb[y * SCREEN_W + x] = colours[c];
        }
    }
}

void bcm_lcdc_test_bars(void)
{
    volatile uint32_t *ctrl = bcm_reg(BCM21553_LCDC_BASE, LCDC_CTRL);
    volatile uint32_t *list = bcm_reg(BCM21553_LCDC_BASE, LCDC_LIST);

    lcdc_test_bars_rgb565();
    /* TODO: program the LCDC DMA list descriptor for TESTBARS_BUF and
     * enable the panel. The descriptor format comes from the Linux LCD
     * driver (linux-ref/kernel). Until then, only the FB is staged. */
    *list = TESTBARS_BUF;      /* placeholder; real list base TBD */
    *ctrl = LCDC_CTRL_EN | LCDC_CTRL_TE;
}
