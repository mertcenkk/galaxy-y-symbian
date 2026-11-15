/*
 * GT-S5360 (`totoro`) board variant.
 *
 * Original code (MIT). Board facts from docs/hardware/bcm21553-totoro.md
 * and the host model s5360/hw.py. This is the EKA2 "Variant" layer: GPIO
 * keys, touch I2C, SD card-detect, PMIC. It overrides the weak
 * totoro_init() referenced by the ASSP boot stub.
 */

#include "bcm21553.h"

void totoro_init(void)
{
    /*
     * TODO(board bring-up, after the ASSP tick + console are stable):
     *   - Keypad matrix rows/cols for HOME/MENU/BACK/VOLUME (IRQ_KEYPAD).
     *   - Touch controller probe on I2C addr 0x20 then 0x48 (GPIO 26/27).
     *   - PMU IRQ on GPIO 34 (IRQ 130, falling).
     *   - SDIO3 card-detect on GPIO 16 (IRQ 112).
     *   - Wi-Fi/BT REG_ON on GPIO 24 (leave de-asserted for now).
     */
    (void)0;
}
