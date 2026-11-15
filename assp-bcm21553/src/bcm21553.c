/*
 * BCM21553 native ASSP support: UART console, INTC, GPT tick, LCDC bars.
 *
 * Original code (MIT). Register facts checked against the GPL Galaxy Y
 * kernel (androidarmv6/android_kernel_samsung_bcm21553-common, cm-11.0):
 *   mach-bcm215xx/include/mach/{hardware.h,irqs.h,reg_irq.h,uncompress.h}
 *   plat-bcmap/gpt.c
 *   drivers/video/broadcom/dss/bcm215xx/{lcdc.c,reg_lcdc.h}
 *   plat-bcmap/csl/csl_lcdc.c, plat-bcmap/include/plat/rdb/brcm_rdb_lcdc.h
 *   drivers/video/broadcom/displays/lcd_ili9341_boe_rev05.h
 *
 * Mirrors the host models in s5360/ (uart.py, intc.py, gpt.py, lcdc.py).
 */

#include "bcm21553.h"

/*
 * Interrupt controller (reg_irq.h). Bank-2 stride is 0x80, not 0x100:
 *   IMR  (enable)        0x000  0x100  0x180
 *   ISR  (raw status)    0x004  0x104  0x184
 *   IMSR (masked status) 0x00C  0x10C  0x18C
 */
#define INTC_IMR0  0x000u
#define INTC_IMR1  0x100u
#define INTC_IMR2  0x180u

static const uint32_t INTC_IMR[3] = { INTC_IMR0, INTC_IMR1, INTC_IMR2 };

/*
 * UART-A: 8250 with a 4-byte stride, byte accesses (uncompress.h:
 * uart_base[UART_LSR << 2]). The bootloader has already set the baud
 * rate; we only poll THRE and write THR.
 */
#define UART_THR      (0u << 2)
#define UART_LSR      (5u << 2)
#define UART_LSR_THRE 0x20u

/* GPT: 32 kHz slow clock when neither CLKSEL bit is set. */
#define GPT_CLK_HZ    32768u
#define GPT_TICK_HZ   1000u

/* LCDC is a DBI/8080 command+data interface, not a scan-out engine. */
#define LCDC_CMDR             0x00u
#define LCDC_DATR             0x04u
#define LCDC_CR               0x18u
#define LCDC_STATUS           0x1Cu
#define LCDC_CR_UNPACKED_888  (1u << 7)
#define LCDC_STATUS_FIFO_EMPTY (1u << 31)
#define LCDC_STATUS_FIFO_FULL  (1u << 30)

/* MIPI DCS commands used by the totoro ILI9341/S6D04H0 panels. */
#define DCS_SET_COLUMN   0x2Au
#define DCS_SET_PAGE     0x2Bu
#define DCS_WRITE_MEMORY 0x2Cu

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off)
{
    /* MMU off: physical == virtual. */
    return (volatile uint32_t *)(phys + off);
}

static volatile uint8_t *uart_reg8(uint32_t off)
{
    return (volatile uint8_t *)(BCM21553_UART_A_BASE + off);
}

/* ---- UART ---------------------------------------------------------- */

void bcm_uart_putc(char c)
{
    while (!(*uart_reg8(UART_LSR) & UART_LSR_THRE)) {
        /* spin until the transmit holding register drains */
    }
    *uart_reg8(UART_THR) = (uint8_t)c;
}

void bcm_uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            bcm_uart_putc('\r');
        }
        bcm_uart_putc(*s++);
    }
}

void bcm_uart_puthex(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift;

    bcm_uart_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        bcm_uart_putc(hex[(v >> shift) & 0xFu]);
    }
}

void bcm_uart_hello(void)
{
    bcm_uart_puts("totoro eka2\n");
}

/* ---- INTC ---------------------------------------------------------- */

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

/* ---- GPT ----------------------------------------------------------- */

void bcm_gpt_start_1khz(void)
{
    const unsigned n = GPT_TICK_CHANNEL;
    volatile uint32_t *csr = bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(n));
    volatile uint32_t *reload = bcm_reg(BCM21553_GPTIMER_BASE, GPT_RELOAD(n));

    /* Same order as gpt_config()/gpt_start(): power on, 32 kHz clock,
     * reload, then enable with the interrupt (and a stale flag cleared). */
    *csr = GPT_CSR_TIMER_PWRON;
    *reload = GPT_CLK_HZ / GPT_TICK_HZ;   /* 32 -> 1.024 kHz */
    *csr = GPT_CSR_TIMER_PWRON | GPT_CSR_INT_EN | GPT_CSR_INT_FLAG |
           GPT_CSR_EN;
}

int bcm_gpt_poll_tick(void)
{
    const unsigned n = GPT_TICK_CHANNEL;
    volatile uint32_t *isr = bcm_reg(BCM21553_GPTIMER_BASE, GPT_ISR);
    volatile uint32_t *csr = bcm_reg(BCM21553_GPTIMER_BASE, GPT_CSR(n));

    if (!(*isr & (1u << n))) {
        return 0;
    }
    *csr |= GPT_CSR_INT_FLAG;               /* write-1-to-clear */
    return 1;
}

/* ---- LCDC ---------------------------------------------------------- */

static void lcdc_wait_not_full(void)
{
    while (*bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS) & LCDC_STATUS_FIFO_FULL) {
    }
}

static void lcdc_cmd(uint32_t c)
{
    lcdc_wait_not_full();
    *bcm_reg(BCM21553_LCDC_BASE, LCDC_CMDR) = c;
}

static void lcdc_data(uint32_t d)
{
    lcdc_wait_not_full();
    *bcm_reg(BCM21553_LCDC_BASE, LCDC_DATR) = d;
}

static void lcdc_window(unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
    lcdc_cmd(DCS_SET_COLUMN);
    lcdc_data(x0 >> 8);
    lcdc_data(x0 & 0xFFu);
    lcdc_data(x1 >> 8);
    lcdc_data(x1 & 0xFFu);
    lcdc_cmd(DCS_SET_PAGE);
    lcdc_data(y0 >> 8);
    lcdc_data(y0 & 0xFFu);
    lcdc_data(y1 >> 8);
    lcdc_data(y1 & 0xFFu);
    lcdc_cmd(DCS_WRITE_MEMORY);
}

void bcm_lcdc_test_bars(void)
{
    /* 4 vertical bands, xRGB8888 (the totoro panel driver is 32 bpp). */
    static const uint32_t colours[4] = {
        0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00FFFFFFu
    };
    volatile uint32_t *cr = bcm_reg(BCM21553_LCDC_BASE, LCDC_CR);
    unsigned band = SCREEN_W / 4u;
    unsigned x, y;

    /*
     * The bootloader has already powered and initialised the panel
     * (Samsung logo). We only open the AHB clock, set a full-screen
     * window and push pixels through the FIFO by PIO, as Linux does in
     * lcd_update_column() for 32 bpp.
     */
    *(volatile uint32_t *)BCM21553_LCDC_AHB_CLK = 1u;

    lcdc_window(0, 0, SCREEN_W - 1u, SCREEN_H - 1u);

    *cr |= LCDC_CR_UNPACKED_888;
    for (y = 0; y < SCREEN_H; y++) {
        for (x = 0; x < SCREEN_W; x++) {
            unsigned c = x / band;
            lcdc_data(colours[c > 3u ? 3u : c]);
        }
    }
    while (!(*bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS) & LCDC_STATUS_FIFO_EMPTY)) {
    }
    *cr &= ~LCDC_CR_UNPACKED_888;
}
