#ifndef BCM21553_H
#define BCM21553_H

#include <stdint.h>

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

#define SCREEN_W 240
#define SCREEN_H 320

#define GPIO_TSP_INT          30
#define GPIO_WLAN_BT_REG_ON   24
#define GPIO_SD_CD            16

volatile uint32_t *bcm_reg(uint32_t phys, uint32_t off);

void bcm_uart_hello(void);
void bcm_intc_enable(unsigned irq);
void bcm_gpt_start_1khz(void);
void bcm_lcdc_test_bars(void);

/* Board-variant hook (weak; the totoro variant overrides it). */
void totoro_init(void);

/* C entry reached from startup.S after the PBL/zImage wrapper hands over. */
void bcm_boot_main(void);

#endif
