# Late drivers

## Audio

I2S at `0x088C0000`, vocoder IRQ 87, aux mic `0x08911000`. Headset
button GPIO 42, MICIN/MICON IRQs 30/12. First native path: I2S
playback of a PCM buffer, no DSP RIP. Hosted path: TinyALSA
`hw:0,0` if the Android kernel still owns the codec.

Stubs: `drivers/audio/`.

## Wi-Fi (optional)

Broadcom 4330 on **SDIO1**, reset GPIO 24 (`WLAN_BT_REG_ON`), 50 MHz,
`SDHC_DEVTYPE_SDIO`. Firmware blobs stay on the Android `/system`
partition or SD (`rom/donor` must not contain them in git). Native
port can either:

- leave Android's `dhd` loaded and bridge packets (hosted), or
- port a minimal SDIO/wlan PDD (large).

Stubs: `drivers/wifi/`.

## Modem

Apps ARM and modem ARM11 share IPC IRQs 94/95 and optional DPRAM.
There is no public host protocol sufficient for voice. Policy:

1. Keep a known-good Android `boot.img` for unbrick.
2. Hosted: do not stop `rild`; EKA2 uses a canned ISI modem
   (qembian stand-in) so Avkon does not panic.
3. Native: leave WCDMA clocks off until IPC is documented.
4. Never rewrite a GSM stack.

Stubs: `drivers/modem/`.
