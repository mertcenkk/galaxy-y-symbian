/* Wi-Fi stub implementation (strategy: optional-sdio-or-hosted-dhd). */

#include "wifi.h"

void wifi_init(void)
{
    /* TODO: keep GPIO24 (WLAN_BT_REG_ON) de-asserted until SDIO1 is ready.
     * The full SDIO/WLAN PDD is a large port; see docs/drivers. */
}

int wifi_up(void)
{
    return 0; /* not implemented yet */
}
