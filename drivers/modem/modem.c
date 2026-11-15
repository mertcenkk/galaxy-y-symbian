/* Modem stub implementation (strategy: canned-isi-hosted; native-radio-off). */

#include "modem.h"

void modem_init(void)
{
    /* TODO: install handlers for IPC_A2C (94) / IPC_C2A (95); do NOT enable
     * WCDMA clocks. A full GSM stack is out of scope (docs/drivers). */
}

void modem_poll(void)
{
    /* TODO: feed the canned ISI stand-in so Avkon does not panic. */
}
