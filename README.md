# Symbian on Samsung Galaxy Y (GT-S5360)

Board-support tree for running **S60 5th Edition (Symbian OS 9.4)** on the
Broadcom BCM21553 Galaxy Y (`totoro`). This is not a flashable ROM: the
open EKA2 kernel plus a legally obtained Nokia user-side still need a
native ASSP, or the hosted Linux path.

Locked OS: **S60 5th Edition**. Primary donor: **Nokia X6** (capacitive).
QEMU-proven fallback donor: **Nokia 5800 RM-356**. Display fallback ROM:
S60 3rd Edition FP2 QVGA.

## Layout

| Path | Role |
|---|---|
| [docs/hardware](docs/hardware) | BCM21553 / totoro dossier (IRQ, clocks, LCD, touch, SD, UART, CWM) |
| [docs/os](docs/os) | OS choice and donor firmware rules |
| [qemu](qemu) | Hybrid ROM compose + `sym94` personality |
| [hosted](hosted) | EKA2 hosted on the phone's Linux kernel |
| [assp-bcm21553](assp-bcm21553) | Native SoC support (INTC, GPT, UART, LCDC, MMU) |
| [variant-totoro](variant-totoro) | GT-S5360 board variant |
| [baseport/totoro](baseport/totoro) | The EKA2 baseport running the 5800 user side natively: variant (incl. BCM4330 Bluetooth/Wi-Fi bring-up in `specific/`), media, input, display, and the `bt/` (`BC02.LDD`) and `wlan/` (`wlanldd.ldd`) stand-ins |
| [docs/drivers](docs/drivers) | Driver status and the BCM4330 specs (Bluetooth works; Wi-Fi firmware runs, S60 side in progress) |
| [drivers](drivers) | Early policy stubs (audio, Wi-Fi, modem) |
| [s5360](s5360) | Host-side Python models and tests |
| [linux-ref](linux-ref) | Pointers to the Linux 2.6.35 kernel used as a datasheet |

## Run tests

```text
python -m unittest discover -s tests -v
```

## Legal

Do not commit Nokia flash files or Samsung proprietary blobs. Keep donor
dumps under `rom/donor/` (gitignored). Kernel register facts are taken
from Samsung/Broadcom GPL Linux sources; native C here is original.
