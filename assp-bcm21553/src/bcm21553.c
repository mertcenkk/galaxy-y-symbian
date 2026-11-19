/*
 * BCM21553 native ASSP support: UART console, INTC, GPT tick, LCDC bars,
 * soft reset and a scratch-RAM breadcrumb for headless diagnostics.
 *
 * Original code (MIT). Register facts checked against the GPL Galaxy Y
 * kernel (androidarmv6/android_kernel_samsung_bcm21553-common, cm-11.0):
 *   mach-bcm215xx/include/mach/{hardware.h,irqs.h,reg_irq.h,uncompress.h,system.h}
 *   plat-bcmap/gpt.c
 *   drivers/video/broadcom/dss/bcm215xx/{lcdc.c,reg_lcdc.h}
 *   plat-bcmap/csl/csl_lcdc.c, plat-bcmap/include/plat/rdb/brcm_rdb_lcdc.h
 *   drivers/video/broadcom/displays/lcd_ili9341_boe_rev05.h
 *
 * Every hardware wait is bounded: on first silicon a gated clock must not
 * hang the stub silently. Timeouts set bits in bcm_diag_flags.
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

/* UART-A: 8250, 4-byte stride, byte accesses (uncompress.h). */
#define UART_THR      (0u << 2)
#define UART_DLL      (0u << 2)
#define UART_DLM      (1u << 2)
#define UART_IER      (1u << 2)
#define UART_FCR      (2u << 2)
#define UART_LCR      (3u << 2)
#define UART_MCR      (4u << 2)
#define UART_LSR      (5u << 2)
#define UART_LSR_THRE 0x20u
#define UART_LCR_DLAB 0x80u
#define UART_LCR_8N1  0x03u

/*
 * UART-A power and clocks, as drivers/serial/8250.c (serial_ucr_pden)
 * and mach-bcm215xx/clock-21553.c (bcm21553_uart_enable) handle them.
 * Linux powers the port down whenever /dev/ttyS0 is closed, so under
 * kexec we must wake it ourselves. Values checked live on the handset:
 * closed IOCR3 0x08601d56 / UCR 0x40, open IOCR3 0x08601556 / UCR 0x10.
 */
#define BCM21553_CLKPWR_BASE      0x08140000u
#define CLKPWR_UARTA_ENABLE       0x50u
#define CLKPWR_UARTA_N            0x54u
#define CLKPWR_UARTA_M            0x58u
#define BCM21553_SYSCFG_BASE      0x08880000u
#define SYSCFG_IOCR3              0x1Cu
#define SYSCFG_IOCR3_UARTA_OFF    0x00000800u
#define SYSCFG_UARTA_AHB_CLK_EN   0x118u
#define UART_UCR                  0x100u      /* Broadcom power control */
#define UCR_PWR_DIS               (1u << 6)   /* power-down enable */
#define UCR_PWR_STATE             (1u << 4)   /* 1 = powered up */
#define UART_PLL_HZ               156000000u  /* clk = 156 MHz * N / M */
#define UART_BAUD                 115200u
#define UART_POWER_SPIN_MAX       200000u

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

/* Poll budgets (uncached MMIO reads; each is well under 1 us). */
#define UART_SPIN_MAX    200000u
#define LCDC_SPIN_MAX    200000u

/* Soft reset (mach/system.h arch_reset). */
#define BCM21553_SOFTRST_BASE  0x088E0000u
#define SOFTRST_SOFTRST        0x00000008u
#define BCM215XX_INFORM3       0x28004010u
#define REBOOT_PREFIX          0x12345670u

uint32_t bcm_diag_flags;

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off)
{
    /* MMU off: physical == virtual. */
    return (volatile uint32_t *)(phys + off);
}

static volatile uint8_t *uart_reg8(uint32_t off)
{
    return (volatile uint8_t *)(BCM21553_UART_A_BASE + off);
}

/* ---- breadcrumb ---------------------------------------------------- */

void bcm_crumb(unsigned idx, uint32_t value)
{
    volatile uint32_t *c = (volatile uint32_t *)BCM_CRUMB_ADDR;

    if (idx < BCM_CRUMB_WORDS) {
        c[idx] = value;
    }
}

void bcm_crumb_clear(void)
{
    unsigned i;

    for (i = 0; i < BCM_CRUMB_WORDS; i++) {
        bcm_crumb(i, 0);
    }
    bcm_crumb(CRUMB_MAGIC, BCM_CRUMB_MAGIC);
}

/* ---- UART ---------------------------------------------------------- */

uint32_t bcm_uart_divisor(uint32_t n, uint32_t m, uint32_t baud)
{
    uint32_t clk;

    if (n == 0u || m == 0u || baud == 0u) {
        return 0u;
    }
    clk = (UART_PLL_HZ / m) * n;              /* as bcm21553_uart_get_rate */
    return (clk + 8u * baud) / (16u * baud);  /* rounded */
}

uint32_t bcm_uart_power_up(void)
{
    volatile uint32_t *ucr = bcm_reg(BCM21553_UART_A_BASE, UART_UCR);
    volatile uint32_t *iocr3 = bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_IOCR3);
    uint32_t n, m, div;
    unsigned spins = 0;

    /* Clocks: AHB gate, then the UART functional clock. */
    *bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_UARTA_AHB_CLK_EN) = 1u;
    *bcm_reg(BCM21553_CLKPWR_BASE, CLKPWR_UARTA_ENABLE) |= 1u;

    /* Power: inverse of serial_ucr_pden(up, 1). */
    *iocr3 &= ~SYSCFG_IOCR3_UARTA_OFF;
    *ucr &= ~UCR_PWR_DIS;
    while (!(*ucr & UCR_PWR_STATE)) {
        if (++spins >= UART_POWER_SPIN_MAX) {
            bcm_diag_flags |= DIAG_UART_POWER_TIMEOUT;
            break;
        }
    }

    /* 115200 8N1 from whatever N/M the clock tree is set to. */
    n = *bcm_reg(BCM21553_CLKPWR_BASE, CLKPWR_UARTA_N) & 0x1FFu;
    m = *bcm_reg(BCM21553_CLKPWR_BASE, CLKPWR_UARTA_M) & 0x1FFu;
    div = bcm_uart_divisor(n, m, UART_BAUD);
    if (div == 0u) {
        div = 1u;
    }
    *uart_reg8(UART_IER) = 0u;
    *uart_reg8(UART_LCR) = UART_LCR_DLAB;
    *uart_reg8(UART_DLL) = (uint8_t)(div & 0xFFu);
    *uart_reg8(UART_DLM) = (uint8_t)(div >> 8);
    *uart_reg8(UART_LCR) = UART_LCR_8N1;
    *uart_reg8(UART_FCR) = 0x07u;             /* enable + reset FIFOs */
    *uart_reg8(UART_MCR) = 0x03u;             /* DTR | RTS */

    return div;
}

/* ---- log ring ------------------------------------------------------ */

static int log_on;

void bcm_log_init(void)
{
    volatile uint32_t *hdr = (volatile uint32_t *)BCM_LOG_HDR_ADDR;

    hdr[1] = 0u;
    hdr[0] = BCM_LOG_MAGIC;
    log_on = 1;
}

void bcm_log_putc(char c)
{
    volatile uint32_t *hdr = (volatile uint32_t *)BCM_LOG_HDR_ADDR;
    uint32_t idx;

    if (!log_on) {
        return;
    }
    idx = hdr[1];
    ((volatile uint8_t *)BCM_LOG_DATA_ADDR)[idx % BCM_LOG_SIZE] = (uint8_t)c;
    hdr[1] = idx + 1u;
}

void bcm_uart_putc(char c)
{
    unsigned spins = 0;

    bcm_log_putc(c);
    if (bcm_diag_flags & DIAG_UART_TIMEOUT) {
        return;  /* UART is dead; don't stall every character */
    }
    while (!(*uart_reg8(UART_LSR) & UART_LSR_THRE)) {
        if (++spins >= UART_SPIN_MAX) {
            bcm_diag_flags |= DIAG_UART_TIMEOUT;
            return;
        }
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

uint32_t bcm_uart_lsr(void)
{
    return *uart_reg8(UART_LSR);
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

uint32_t bcm_gpt_wait_ticks(uint32_t ticks, uint32_t max_polls)
{
    uint32_t got = 0, polls = 0;

    while (got < ticks && polls < max_polls) {
        got += (uint32_t)bcm_gpt_poll_tick();
        polls++;
    }
    return got;
}

/* ---- LCDC ---------------------------------------------------------- */

static int lcdc_wait_not_full(void)
{
    unsigned spins = 0;

    while (*bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS) & LCDC_STATUS_FIFO_FULL) {
        if (++spins >= LCDC_SPIN_MAX) {
            bcm_diag_flags |= DIAG_LCDC_TIMEOUT;
            return 0;
        }
    }
    return 1;
}

static int lcdc_cmd(uint32_t c)
{
    if (!lcdc_wait_not_full()) {
        return 0;
    }
    *bcm_reg(BCM21553_LCDC_BASE, LCDC_CMDR) = c;
    return 1;
}

static int lcdc_data(uint32_t d)
{
    if (!lcdc_wait_not_full()) {
        return 0;
    }
    *bcm_reg(BCM21553_LCDC_BASE, LCDC_DATR) = d;
    return 1;
}

static int lcdc_window(unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
    return lcdc_cmd(DCS_SET_COLUMN) &&
           lcdc_data(x0 >> 8) && lcdc_data(x0 & 0xFFu) &&
           lcdc_data(x1 >> 8) && lcdc_data(x1 & 0xFFu) &&
           lcdc_cmd(DCS_SET_PAGE) &&
           lcdc_data(y0 >> 8) && lcdc_data(y0 & 0xFFu) &&
           lcdc_data(y1 >> 8) && lcdc_data(y1 & 0xFFu) &&
           lcdc_cmd(DCS_WRITE_MEMORY);
}

uint32_t bcm_lcdc_cr(void)
{
    return *bcm_reg(BCM21553_LCDC_BASE, LCDC_CR);
}

uint32_t bcm_lcdc_status(void)
{
    return *bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS);
}

void bcm_lcdc_test_bars(void)
{
    /* 4 vertical bands, xRGB8888 (the totoro panel driver is 32 bpp). */
    static const uint32_t colours[4] = {
        0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00FFFFFFu
    };
    volatile uint32_t *cr = bcm_reg(BCM21553_LCDC_BASE, LCDC_CR);
    unsigned band = SCREEN_W / 4u;
    unsigned x, y, spins = 0;

    /*
     * The bootloader (or Linux, under kexec) has already powered and
     * initialised the panel. Open the AHB clock, set a full-screen window
     * and push pixels through the FIFO by PIO, as Linux does in
     * lcd_update_column() for 32 bpp.
     */
    *(volatile uint32_t *)BCM21553_LCDC_AHB_CLK = 1u;

    if (!lcdc_window(0, 0, SCREEN_W - 1u, SCREEN_H - 1u)) {
        return;
    }

    *cr |= LCDC_CR_UNPACKED_888;
    for (y = 0; y < SCREEN_H; y++) {
        for (x = 0; x < SCREEN_W; x++) {
            unsigned c = x / band;
            if (!lcdc_data(colours[c > 3u ? 3u : c])) {
                *cr &= ~LCDC_CR_UNPACKED_888;
                return;
            }
        }
    }
    while (!(*bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS) & LCDC_STATUS_FIFO_EMPTY)) {
        if (++spins >= LCDC_SPIN_MAX) {
            bcm_diag_flags |= DIAG_LCDC_TIMEOUT;
            break;
        }
    }
    *cr &= ~LCDC_CR_UNPACKED_888;
}

void bcm_lcdc_fill_rect(unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                        uint32_t rgb)
{
    volatile uint32_t *cr = bcm_reg(BCM21553_LCDC_BASE, LCDC_CR);
    unsigned n, i, spins = 0;

    if (x0 >= SCREEN_W || y0 >= SCREEN_H || x1 < x0 || y1 < y0) {
        return;
    }
    if (x1 >= SCREEN_W) {
        x1 = SCREEN_W - 1u;
    }
    if (y1 >= SCREEN_H) {
        y1 = SCREEN_H - 1u;
    }
    *(volatile uint32_t *)BCM21553_LCDC_AHB_CLK = 1u;
    if (!lcdc_window(x0, y0, x1, y1)) {
        return;
    }
    *cr |= LCDC_CR_UNPACKED_888;
    n = (x1 - x0 + 1u) * (y1 - y0 + 1u);
    for (i = 0; i < n; i++) {
        if (!lcdc_data(rgb)) {
            *cr &= ~LCDC_CR_UNPACKED_888;
            return;
        }
    }
    while (!(*bcm_reg(BCM21553_LCDC_BASE, LCDC_STATUS) & LCDC_STATUS_FIFO_EMPTY)) {
        if (++spins >= LCDC_SPIN_MAX) {
            bcm_diag_flags |= DIAG_LCDC_TIMEOUT;
            break;
        }
    }
    *cr &= ~LCDC_CR_UNPACKED_888;
}

/* ---- watchdog ------------------------------------------------------ */

static uint32_t wdt_cr;          /* 0 = not armed or kicking stopped */

uint32_t bcm_wdt_start(uint32_t seconds)
{
    if (seconds == 0u) {
        seconds = 1u;
    }
    if (seconds > WDT_CR_LD_MASK) {
        seconds = WDT_CR_LD_MASK;
    }
    /*
     * If it fires, boot back into recovery: the bootloader reads INFORM3
     * after any reset that keeps scratch RAM (a battery pull clears it).
     */
    *(volatile uint32_t *)BCM215XX_INFORM3 = REBOOT_PREFIX | REBOOT_MODE_RECOVERY;
    wdt_cr = WDT_CR_EN | WDT_CR_SRSTEN | WDT_CR_CLKS_1HZ | seconds;
    *bcm_reg(BCM21553_WDT_BASE1, 0) = wdt_cr;
    return wdt_cr;
}

void bcm_wdt_kick(void)
{
    if (wdt_cr) {
        *bcm_reg(BCM21553_WDT_BASE1, 0) = wdt_cr;   /* any write reloads */
    }
}

void bcm_wdt_stop_kicking(void)
{
    wdt_cr = 0u;
}

/* ---- reset --------------------------------------------------------- */

void bcm_soft_reset(uint32_t reboot_mode)
{
    /* As arch_reset(): tell the bootloader the mode, then pulse SOFTRST. */
    *(volatile uint32_t *)BCM215XX_INFORM3 = REBOOT_PREFIX | reboot_mode;
    *bcm_reg(BCM21553_SOFTRST_BASE, 0) = SOFTRST_SOFTRST;
    for (;;) {
    }
}

/* ---- cold-boot pinmux & PMU (MAX8986 on I2C1) ---------------------- */

#define SYSCFG_IOCR0              0x00u
#define SYSCFG_IOCR2              0x0Cu
#define SYSCFG_IOCR4              0x20u
#define SYSCFG_IOCR3_TWIF_ENB     (1u << 21)

#define CLKPWR_HSBSC_ENABLE       0x1B8u

#define BCM21553_I2C1_BASE        0x088A0020u
#define I2C_CS                    0x00u
#define I2C_TIM                   0x04u
#define I2C_DAT                   0x08u
#define I2C_TOUT                  0x0Cu
#define I2C_RCM                   0x10u
#define I2C_FCR                   0x1Cu
#define I2C_IER                   0x24u
#define I2C_ISR                   0x28u
#define I2C_CLKEN                 0x2Cu
#define I2C_CS_EN                 0x01u
#define I2C_CS_START              0x02u
#define I2C_CS_STOP               0x04u
#define I2C_CS_READ               0x06u
#define I2C_CS_ACK                0x08u
#define I2C_CS_SCL                0x40u
#define I2C_CS_SDA                0x80u
#define I2C_CS_CMDMASK            0x06u
#define I2C_ISR_BUSY              0x80u
#define I2C_ISR_DONE              0x08u
#define I2C_ISR_ERR               0x04u
#define I2C_ISR_NOACK             0x01u
#define I2C_CLKEN_AUTOSENSE       0x80u
#define I2C_SPIN_MAX              100000u

#define MAX8986_PM_ADDR           0x08u
#define MAX8986_D1OPMODCTRL       0x17u
#define MAX8986_A1_D1_LDOCTRL     0xB3u

static volatile uint8_t *i2c1_reg8(uint32_t off)
{
    return (volatile uint8_t *)(BCM21553_I2C1_BASE + off);
}

static int i2c1_idle(void)
{
    unsigned i;
    for (i = 0u; i < I2C_SPIN_MAX; i++) {
        if (!(*i2c1_reg8(I2C_ISR) & I2C_ISR_BUSY)) {
            return 1;
        }
    }
    return 0;
}

static int i2c1_cmd(uint8_t cs)
{
    unsigned i;
    uint8_t isr = 0u;

    if (!i2c1_idle()) {
        return -1;
    }
    *i2c1_reg8(I2C_CS) = cs;
    for (i = 0u; i < I2C_SPIN_MAX; i++) {
        isr = *i2c1_reg8(I2C_ISR) & 0x0Fu;
        if (isr) {
            break;
        }
    }
    *i2c1_reg8(I2C_ISR) = isr;
    *i2c1_reg8(I2C_CS) = (uint8_t)(*i2c1_reg8(I2C_CS) & ~I2C_CS_CMDMASK);
    return ((isr & I2C_ISR_DONE) && !(isr & I2C_ISR_ERR)) ? (int)isr : -1;
}

static int i2c1_out(uint8_t byte)
{
    unsigned i;
    uint8_t isr = 0u;

    if (!i2c1_idle()) {
        return 0;
    }
    *i2c1_reg8(I2C_CS) = (uint8_t)(I2C_CS_SDA | I2C_CS_SCL | I2C_CS_EN);
    *i2c1_reg8(I2C_DAT) = byte;
    for (i = 0u; i < I2C_SPIN_MAX; i++) {
        isr = *i2c1_reg8(I2C_ISR) & 0x0Fu;
        if (isr) {
            break;
        }
    }
    *i2c1_reg8(I2C_ISR) = isr;
    return ((isr & I2C_ISR_DONE) && !(isr & (I2C_ISR_ERR | I2C_ISR_NOACK)) &&
            !(*i2c1_reg8(I2C_CS) & I2C_CS_ACK));
}

static void i2c1_ensure_init(void)
{
    const uint8_t idle = (uint8_t)(I2C_CS_SDA | I2C_CS_SCL | I2C_CS_EN);

    *bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_IOCR3) |= SYSCFG_IOCR3_TWIF_ENB;
    *bcm_reg(BCM21553_CLKPWR_BASE, CLKPWR_HSBSC_ENABLE) = 1u;
    if (*i2c1_reg8(I2C_CLKEN) & I2C_CLKEN_AUTOSENSE) {
        *i2c1_reg8(I2C_CLKEN) = (uint8_t)(*i2c1_reg8(I2C_CLKEN) & ~I2C_CLKEN_AUTOSENSE);
    }
    if ((*i2c1_reg8(I2C_CS) & idle) != idle) {
        /* Cold-boot init matching Linux bcm1161_i2c_enable_controller(). */
        *i2c1_reg8(I2C_CS) = (uint8_t)(I2C_CS_SDA | I2C_CS_SCL);
        *i2c1_reg8(I2C_RCM) = 0u;
        *i2c1_reg8(I2C_TIM) = 0x6Bu;
        *i2c1_reg8(I2C_ISR) = 0x0Fu;
        *i2c1_reg8(I2C_IER) = 0u;
        *(volatile uint16_t *)(BCM21553_I2C1_BASE + I2C_TOUT) = 0x00FFu;
        *i2c1_reg8(I2C_FCR) = 0x80u;
        *i2c1_reg8(I2C_CS) = idle;
    }
}

static int pmu_read(uint8_t reg)
{
    const uint8_t idle = (uint8_t)(I2C_CS_SDA | I2C_CS_SCL | I2C_CS_EN);
    int v = -1;

    i2c1_ensure_init();
    if (i2c1_cmd((uint8_t)(idle | I2C_CS_START)) >= 0 &&
        i2c1_out((uint8_t)(MAX8986_PM_ADDR << 1)) &&
        i2c1_out(reg) &&
        i2c1_cmd((uint8_t)(idle | I2C_CS_START | I2C_CS_ACK)) >= 0 &&
        i2c1_out((uint8_t)((MAX8986_PM_ADDR << 1) | 1u)) &&
        i2c1_cmd((uint8_t)(idle | I2C_CS_READ | I2C_CS_ACK)) >= 0) {
        v = *i2c1_reg8(I2C_DAT);
    }
    (void)i2c1_cmd((uint8_t)(idle | I2C_CS_STOP));
    return v;
}

static int pmu_write(uint8_t reg, uint8_t val)
{
    const uint8_t idle = (uint8_t)(I2C_CS_SDA | I2C_CS_SCL | I2C_CS_EN);
    int ok = 0;

    i2c1_ensure_init();
    if (i2c1_cmd((uint8_t)(idle | I2C_CS_START)) >= 0 &&
        i2c1_out((uint8_t)(MAX8986_PM_ADDR << 1)) &&
        i2c1_out(reg) &&
        i2c1_out(val)) {
        ok = 1;
    }
    (void)i2c1_cmd((uint8_t)(idle | I2C_CS_STOP));
    return ok ? 0 : -1;
}

/*
 * board_sysconfig(SYSCFG_SDHC3, INIT + ENABLE): mux SD3 pins, enable CMD/DAT
 * pull-ups, and set 6 mA drive strength so microSD works on cold boot.
 */
void bcm_sd_pinmux(void)
{
    volatile uint32_t *iocr0 = bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_IOCR0);
    volatile uint32_t *iocr2 = bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_IOCR2);
    volatile uint32_t *iocr4 = bcm_reg(BCM21553_SYSCFG_BASE, SYSCFG_IOCR4);

    *iocr0 &= ~0x3u;
    *iocr2 = (*iocr2 & ~((3u << 19) | (3u << 22))) | (1u << 19) | (1u << 22);
    *iocr4 = (*iocr4 & ~((7u << 6) | (7u << 9))) | (4u << 6) | (4u << 9);
}

/*
 * Ensure MAX8986 DLDO1 ("sd_a_vdd", 3.0 V) is powered on for microSD.
 * Read-first: if already enabled (under kexec from CWM), writes nothing.
 */
int bcm_pmu_enable_sd(void)
{
    int op = pmu_read(MAX8986_D1OPMODCTRL);
    int vreg;
    uint32_t start;

    if (op < 0) {
        return -1;
    }
    if ((op & 0x0Cu) == 0) {
        return 0;   /* PC2PC1_01 == 00: already ON in active mode */
    }
    vreg = pmu_read(MAX8986_A1_D1_LDOCTRL);
    if (vreg < 0) {
        return -1;
    }
    /* DLDO1 voltage bits [6:4] = 7 (3.0 V); active ON, DSM ECO = 0x11. */
    if (pmu_write(MAX8986_A1_D1_LDOCTRL, (uint8_t)((vreg & ~0x70) | 0x70)) != 0 ||
        pmu_write(MAX8986_D1OPMODCTRL, 0x11u) != 0) {
        return -1;
    }
    start = bcm_irq_ticks;
    while (bcm_irq_ticks - start < 15u) {
    }
    return 0;
}
