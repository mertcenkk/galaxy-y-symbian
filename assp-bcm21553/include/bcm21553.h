#ifndef BCM21553_H
#define BCM21553_H

#include <stdint.h>

/* Physical bases: mach-bcm215xx/include/mach/hardware.h */
#define BCM21553_LCDC_BASE     0x08030000u
#define BCM21553_SDIO1_BASE    0x08110000u
#define BCM21553_SDIO3_BASE    0x08400000u
#define BCM21553_INTC_BASE     0x08810000u
#define BCM21553_UART_A_BASE   0x08820000u
#define BCM21553_GPTIMER_BASE  0x08830100u
#define BCM21553_I2S_BASE      0x088C0000u
#define BCM21553_GPIO_BASE     0x088CE000u
#define BCM21553_V3D_BASE      0x08950000u
#define BCM21553_SCRATCH_BASE  0x28000000u

/* DRAM visible to the AP: CONFIG_SDRAM_BASE_ADDR in totoro defconfigs. */
#define BCM21553_SDRAM_BASE    0x81600000u

/* LCDC AHB clock gate (plat-bcmap/csl/csl_lcdc.c CSL_LCDC_ENA_AHB_CLK). */
#define BCM21553_LCDC_AHB_CLK  0x0888012Cu

#define IRQ_UARTA     2
#define IRQ_KEYPAD    5
#define IRQ_GPT1      11
#define IRQ_SDIO1     27
#define IRQ_SDIO3     57
#define IRQ_LCD_TEAR  83
#define IRQ_AUDVOC    87
#define IRQ_IPC_A2C   94
#define IRQ_IPC_C2A   95

#define INTC_IMSR0    0x00Cu
#define INTC_IMSR1    0x10Cu
#define INTC_IMSR2    0x18Cu

/*
 * GPT block (plat-bcmap/gpt.c). One shared ISR word, then six channels
 * at a 0x10 stride. All channels share IRQ_GPT1.
 */
#define GPT_ISR                 0x00u
#define GPT_CSR(n)              (0x10u * (n) + 0x04u)
#define GPT_RELOAD(n)           (0x10u * (n) + 0x08u)
#define GPT_VALUE(n)            (0x10u * (n) + 0x0Cu)
#define GPT_CSR_EN              (1u << 31)
#define GPT_CSR_CLKSEL          (1u << 30)  /* 26 MHz */
#define GPT_CSR_INT_EN          (1u << 27)
#define GPT_CSR_CLKSEL1         (1u << 25)  /* 1 MHz */
#define GPT_CSR_TIMER_PWRON     (1u << 24)
#define GPT_CSR_INT_FLAG        (1u << 0)   /* write 1 to clear */
#define GPT_NUM                 6u
#define GPT_TICK_CHANNEL        1u          /* Linux clockevent uses index 1 */

#define SCREEN_W 240
#define SCREEN_H 320

#define GPIO_TSP_INT          30
#define GPIO_WLAN_BT_REG_ON   24
#define GPIO_SD_CD            16

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off);

void bcm_uart_putc(char c);
void bcm_uart_puts(const char *s);
void bcm_uart_puthex(uint32_t v);
void bcm_uart_hello(void);

void bcm_intc_enable(unsigned irq);

void bcm_gpt_start_1khz(void);
int  bcm_gpt_poll_tick(void);   /* 1 if a tick expired (and was acked) */

void bcm_lcdc_test_bars(void);

/* Board-variant hook (weak; the totoro variant overrides it). */
void totoro_init(void);

/* C entry from startup.S: Linux boot protocol r1/r2. */
void bcm_boot_main(uint32_t machine, uint32_t atags);

#endif
