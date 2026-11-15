/*
 * Modem stub: canned ISI replies, radio left off natively.
 * Facts: Apps<->CP software IRQs 94/95 (IPC_A2C / IPC_C2A).
 */

#ifndef DRIVER_MODEM_H
#define DRIVER_MODEM_H

void modem_init(void);
/* Answer an Avkon telephony request with a canned ISI response. */
void modem_poll(void);

#endif
