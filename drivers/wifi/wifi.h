/*
 * Wi-Fi stub: Broadcom BCM4330 on SDIO1.
 * Facts: SDIO1 0x08110000, IRQ 27, reset GPIO 24 (WL_REG_ON; BT is GPIO 21 VREG / 20 RST_N), 50 MHz.
 */

#ifndef DRIVER_WIFI_H
#define DRIVER_WIFI_H

void wifi_init(void);
/* 0 = powered down / reset de-asserted; 1 = link up. */
int wifi_up(void);

#endif
