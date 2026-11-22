# Late drivers

> The working Bluetooth and Wi-Fi drivers are in the baseport (`baseport/totoro/specific/totoro_bt.cpp`,
> `totoro_wifi.cpp`, `bt/`, `wlan/`); status in `docs/drivers/audio-wifi-modem.md`. These stubs predate them.

Policy-first stubs; see `docs/drivers/audio-wifi-modem.md` and the host
models in `s5360/drivers.py`. None of these are built until the ASSP
UART/tick/LCDC path is proven.

| Path | Strategy |
|---|---|
| `audio/` | I2S PCM playback first, no DSP RIP |
| `wifi/` | SDIO1 BCM4330, optional (or leave Android `dhd` bridged in hosted) |
| `modem/` | Canned ISI replies; keep radio off natively |

Each stub exposes a tiny init/strategy API so the ASSP can link them
without pulling in hardware-specific code yet.
