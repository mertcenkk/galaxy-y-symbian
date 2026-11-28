# Late drivers

## Audio

I2S at `0x088C0000`, vocoder IRQ 87, aux mic `0x08911000`. Headset
button GPIO 42, MICIN/MICON IRQs 30/12. First native path: I2S
playback of a PCM buffer, no DSP RIP. Hosted path: TinyALSA
`hw:0,0` if the Android kernel still owns the codec.

Stubs: `drivers/audio/`.

## Bluetooth

BCM4330's BT core on **UART-B** (`0x08821000`, IRQ 3), H4 at 115200 8N1
from reset. Power: GPIO 21 `BT_VREG` (high = on), GPIO 20 `BT_RST_N`
(low = reset); on = RST_N low, VREG high, RST_N high (`bcm_rfkill.c`).
The 32 kHz sleep clock comes from the PMU (no GPIO).

The 5800 user side has `bt.prt`, Nokia's HCI v1 `Hci.dll` and the BT
engine/UI. Its kernel drivers `BC02.LDD` / `bc02_uart1.PDD` are in the
original firmware's core but dropped from the hybrid (OMAP hardware).
Despite the names and `bluetooth.ini`'s `ProductType = Epoc TI`, Hci.dll
talks **Nokia H4+** (even-padded H4 plus negotiation/alive packets) and
expects a **Broadcom BCM2048** (or CSR): see
[bt-bc02-interface.md](bt-bc02-interface.md). Plan:

1. **Phase 1 (done in code, `specific/totoro_bt.cpp`)**: power the chip,
   bring up UART-B, `HCI_Reset`, `Read_Local_Version`, `Read_BD_ADDR`,
   `Read_Local_Name` against the ROM firmware. Opt-in: board config
   `bt.enable=1` (`bt.delay_s`, default 10; `bt.keep=1` leaves it on).
   Result: `totoro BT:` log lines and breadcrumb word 53
   (`0xB7 << 24 | stage << 16 | error << 12 | manufacturer`, stage 7 =
   all four commands answered; decode with `s5360.bt.crumb_unpack`).
   **Result (2026-11-21, handset):** breadcrumb `0xB707000F`: stage 7,
   no error, manufacturer `0x000F` (Broadcom). Power sequence, UART-B
   bring-up and all four HCI commands work against the ROM firmware.
   The `totoro BT:` lines had already left the 8 KB log ring by the
   time it was read, so the reboot chord now repeats them (`BT R`).
   Second run: HCI 6 rev `0x1000`, LMP 6 sub `0x4103` (Bluetooth 4.0),
   manufacturer `0x000F`, name `BCM4330B1`, no LSR errors, done 10 s
   after boot. A BD_ADDR came back as well, but not the phone's own
   address: Android sets that from `/efs` after patchram (phase 2).
2. **Phase 2a (works on the handset, 2026-11-21)**: patchram.
   Result: breadcrumb `0xB708000F`; 271/271 records (52,654 bytes) in
   7.6 s, probe done 17 s after boot, no LSR errors; HCI revision
   `0x1000` → `0x128c` (LMP sub stays `0x4103`); BD_ADDR now the phone's
   own; local name "Totoro - BCM4330B1 26 MHz Class 1.5 NoExtLNA FCBGA"
   (set by Samsung's patch, so it really runs). The boot stub stages
   `BCM4330.HCD` (the phone's `/system/etc/firmware/BCM4330B1_002.001.003.0634.0652.hcd`)
   and `BTADDR.TXT` (the phone's `/data/.nvmac_bt.info`) from the card at
   `0x81700000`; `totoro_bt.cpp` sends Download_Minidriver, the 271 HCD
   records, resets, then writes the BD_ADDR (`0xFC01`). Both files stay on
   the card and in `rom/donor/`, never in git. `bt.patch=0` skips it.
3. **Phase 2b (Bluetooth On works, 2026-11-21)**: `baseport/totoro/bt/`
   (`BC02.LDD`, placeholder `BC02_UART1.PDD`) over the variant's
   interrupt-driven UART-B transport (`TotoroBtOpen/Read/Write`), plus a
   fake-modem reply for Hci.dll's BT-address query (PN_INFO 17 → 18,
   `tools/totoro/qembian-patches/bt-address-reply.patch`; without it S60
   said "Unable to perform operation"). On the handset: Bluetooth On,
   inquiry found a laptop by name, an ACL link came up (remote name,
   features, version, 38 ACL packets) and was then disconnected.
   Later the same day: **pairing with the laptop works, and a file sent
   from the phone arrived on the laptop** (OBEX Object Push; Windows
   accepts it only while "Receive files" / `fsquirt` is open, otherwise
   it ends the link with reason 0x13). Sniff mode enter/exit works.
   Not done: the chip stays powered (no BT_WAKE / sleep protocol), UART-B
   stays at 115200 (Hci.dll's 4 Mbit/s switch is ignored).
   The reboot chord prints the last 64 HCI items
   (`BT R: hci`, decode with `s5360.bt.history_text`).
   Design: a `BC02.LDD` stand-in implementing the channel Hci.dll
   uses (Read/Write one packet with type byte, TCommConfigV01 controls,
   CTS always set), faking the H4+ negotiation/alive replies and choosing
   `man_id`/`ver_id` so Hci.dll does not send BCM2048 patches or vendor
   commands; the BCM4330's own init stays in the kernel (phase 2a).

## Wi-Fi (optional)

Broadcom 4330 on **SDIO1**, power GPIO 24 (`WL_REG_ON`, WLAN only),
host wake GPIO 18, clock request GPIO 37, SDIO pins GPIO 52–57, 50 MHz,
`SDHC_DEVTYPE_SDIO`. The 5800's `wlanldd.ldd` / `wlanpdd.pdd` /
`pltwlanpdd.pdd` are not in the dump either; the BCM4330 is FullMAC, so
a `wlanldd` stand-in can map the WLAN engine's management calls onto
firmware ioctls instead of porting a MAC layer.

What the 5800's WLAN user side expects from the kernel (one `wlan` LDD,
management unit 1 with 23 OID commands and 14 indications, data unit 0
with Ethernet II frames in a shared 0xBAB4-byte block, EAPOL handshakes
in user space): [wlan-interface.md](wlan-interface.md). The 5800's own
chip was a TI TNETW (WL1251 class) on SPI behind Nokia's UMAC + WHA, so
the stand-in is a whole replacement `wlanldd.ldd` (plus a `wlan.phys`
PDD that must load), not a WHA PDD.

Facts for the native driver (Linux `board-totoro.c`, `clock-21553.c`,
`reg_syscfg.h`, 2026-11-21):

- **Power** (`bcm_wlan_power_on`): if BT is off (GPIO 20 low), GPIO 21
  (`BT_VREG`) high and 50 ms, then GPIO 24 (`WL_REG_ON`) high and 150 ms,
  then rescan SDIO1. GPIO 21 is the chip's shared regulator: the BT
  driver keeps it high. Off: GPIO 24 low, and GPIO 21 low only if BT is
  off.
- **GPIO 24 is a GPIO**: `board-totoro.c` clears
  `SYSCFG_IOCR6_GPIO25_24_MUX` (bit 19) at init; the LCD does not own it.
- **SDIO1 clocks**: CLKPWR `+0x30` enable, `+0x34` divider (104 MHz /
  ((div + 1) * 2), or the 24/48 MHz select bits), SYSCFG `+0x138` AHB.
  Linux runs it at 50 MHz base. Pinmux IOCR0 `SD1_MUX` bits 3–4, pulls
  IOCR2 bits 24–27, drive IOCR4 bits 27–29 / IOCR6 bits 10–12. Platform
  flags `SDHC_DEVTYPE_SDIO | SDHC_MANUAL_SUSPEND_RESUME |
  SDHC_DISABLE_PED_MODE`; `vddo_sdio1` has no regulator mapping on
  totoro (always on, to be confirmed by the probe).
- **Phase 1 probe works (handset, 2026-11-22)**, `specific/totoro_wifi.cpp`,
  board config `wifi.enable=1` (25 s after boot, `WF R` lines on the
  reboot chord): SDIO1 host v`8101`, caps `69ed34b4`, 52 MHz base; OCR
  `a0ffff00` (2 functions), RCA 1, CCCR `32`, CIS manf **`02d0` card
  `4330`**; **chip ID `16434330`** (BCM4330 rev 3, package 4, 6 cores,
  AI backplane), 0.56 s. Found on the way (runs 1–4): CMD52 can't read
  the backplane (bcmdhd only does 2/4-byte CMD53 reads there); and with
  ChipClockCSR `0x28` ALP is "available" but **the first backplane read
  stalls** (host waits for data, present state `1ff80206`) until `0x21`
  (force ALP) is written. CMD53 works in 1- and 4-bit mode; a CCCR
  `0x06` I/O abort recovers the card after a stalled read.
- **Phase 2a: the firmware boots (handset, 2026-11-22)**, same file,
  after the probe (`wifi.fw=0` skips it). The boot stub stages
  `BCM4330.BIN` + `NVRAM.TXT` at `0x81780000`; spec:
  [bcm4330-download.md](bcm4330-download.md). Result: EROM cores cc
  `18000000`, SDIO device `18002000`, ARM CM3 `18003000`, SOCRAM
  `18004000` rev 13 (wrappers `+0x100000`); RAM 288 KB (coreinfo
  `00051030`); firmware 212,209 bytes in 102 ms (64-byte CMD53 byte-mode
  writes), read-back clean; nvram 736 bytes at `0x47D1C`, token
  `FF4700B8`; HT after 11 polls; `sdpcm_shared` at `0x22774`, flags 1,
  no trap; **F2 ready** (IORDY `06`); mailbox `00040008` (protocol 4,
  FWREADY); intstatus `208000c0` (a frame is already waiting). 201 ms
  from staging to F2 ready.
- **Phase 2b: the first ioctl works (handset, 2026-11-22)**, same file
  (`wifi.ioctl=0` skips it): SDPCM frames over F2 (fixed-address CMD53
  reads, 32-byte head then the rest), credit from the header window,
  CDC `WLC_GET_VAR "ver"` (288-byte frame, one CMD53). Result: a
  header-only event frame granting credit (window 6, then 7), then the
  control reply (seq 1, 284 bytes, id 1, status 0): **"wl0: Jul 25 2011
  14:37:52 version 5.90.100.250 (BTAMP WFD)"**, 72 ms. Next: the
  `wlanldd.ldd` stand-in ([wlan-interface.md](wlan-interface.md)),
  scanning first.
- **Phase 3 round 1 (in code, 2026-11-22; S60 has not used it yet).**
  The probe became a persistent transport (`totoro_wifi.cpp`:
  `TotoroWifiOpen` / `Close` / `Ioctl` / `Mac`, a 20 ms frame poller,
  everything on SDIO1 under one mutex, frames over 512 bytes in F2
  blocks of 512; `wifi.keep=1` keeps the chip up after the boot
  bring-up). `baseport/totoro/wlan/`: `wlanldd.ldd` stand-in (factory
  `wlan`, units 0/1, the 0xBAB4 shared blocks via `DSharedIoBuffer`,
  indications, the 23 OIDs: configure/tuning accepted, connect not yet)
  and `wlanldd_fw.cpp` (dhd's pre-init ioctls, escan, events →
  802.11 probe responses with RCPI, "scan completed" only after the
  engine re-arms RX), plus a `wlanpdd.pdd` placeholder (`wlan.phys`).
  Spec: [bcm4330-scan.md](bcm4330-scan.md); host model `s5360/wlan.py`.
  First handset result: S60 never loaded the drivers (`pdd loads 0`).
- **Phase 3 done: WPA2 Wi-Fi works (handset, 2026-11-22).** Settings →
  Connectivity shows WLAN, the search lists the networks around, the
  phone connects to a WPA2-PSK access point and the browser loads pages
  (`data 39/39` frames on the first page). What it took, in order (the
  details and addresses are in [wlan-interface.md](wlan-interface.md)
  section 8):
  1. **WLAN on in Feature Manager:** the fake modem's product-profile
     reply (`1B 29`) said "no WLAN". New board key `modem.pp=0108:1`
     (qembian patch `modem-pp-wlan.patch`).
  2. **wlanhwinit's two synchronous modem reads** (`1B 23` MAC, `23 04`
     NVS) answered by the modem core; the MAC comes from
     `modem.wlan_mac` (normal order; the core reverses it, as wlanhwinit
     does). Unanswered, the engine hung at start-up and took ConnMon,
     CFServer and the power key with it.
  3. Driver fixes found with the new kernel event recorder
     (`totoro_evtrace.cpp`, `EV R` / `EV E` lines: WLAN DLL loads,
     driver loads, thread exits, faults with registers): a 96-byte iovar
     buffer too small for the escan; the shared block mapped into the
     kernel instead of the engine (KERN-EXEC 3); the LDD's DFC queue
     re-created on every reload (second load failed); scan results
     racing the Scan OID completion.
  4. **Round 2 in `wlanldd`:** Connect (`WLC_SET_SSID` with BSSID,
     `wsec`/`wpa_auth` from the RSN/WPA IE, `sup_wpa 0`, completion on
     `WLC_E_SET_SSID`), Disconnect, AddCipherKey (`wsec_key`),
     Enable/DisableUserData, GetLastRcpi, EAPOL on unit 1 and Ethernet
     data on unit 0 over SDPCM channel 2 (`TotoroWifiSendData`), link
     loss and deauth as "media disconnect".
  5. **Data MAC:** WlanPkt's `DoControl(0)` takes a raw buffer; written as
     a descriptor it failed, and DHCP went out from `00:00:00:00:00:00`.

  `WF R` lines on the reboot chord: scan log (raw scan OIDs and results),
  connect/keys/EAPOL/data counters, firmware events, key layout (never the
  key), the first data frame. **The phone's own MAC (2026-11-27, in code):**
  Samsung's dhd reads `/data/.nvmac.info` (CM11: `/data/misc/wifi/.nvmac.info`,
  `02:00:00:00:00:5A` on this unit, Samsung OUI, one above the BT address in
  `.nvmac_bt.info`) and sets it with `cur_etheraddr` before the interface goes
  up (`dhd_custom_sec.c`). Here: the card's `WLANMAC.TXT` (that file, pulled
  read-only to `rom/donor/`, never in git) is staged by the boot stub at
  `0x81780020` (header word 5 = length, word 6 = `WMC1`);
  `TotoroWifiStagedMac` parses it, Phase2b sets `cur_etheraddr` before
  reading it back (`wifi.mac=0` keeps the firmware default), and
  `TotoroModemInit` puts `modem.wlan_mac=<it>` first in the fake modem's config,
  so wlanhwinit (which asks while S60 starts, before the 25 s bring-up), the
  NIF and the AP all see one address. Without the file everything stays as
  before (`modem.wlan_mac` in `profile.toml` = the firmware default
  `00:90:4c:c5:12:38`). Log: `totoro WF: WLANMAC.TXT ...`, `MAC ... (set 0)`,
  `WF R: MAC ... (WLANMAC.TXT used, set 0)`. Handset 2026-11-27: the MAC
  shows correctly in S60.
  **"Wrong password" with the right one (2026-11-26/27):** the AP deauths
  after message 2 with reason 2. Lead: the association request's RSN IE was
  the firmware's own (we parsed the engine's `ieData` only for `wsec` /
  `wpa_auth`), while Eapol.dll puts the engine's IE in message 2; an AP that
  compares them (hostapd: "WPA IE in msg 2/4 differs from the one in
  (Re)AssocReq") deauths with exactly reason 2. Now `Connect` sets iovar
  `wpaie` to the engine's RSN/WPA element before `WLC_SET_SSID`, as
  bcmdhd's `wl_iw_set_wpaie` does for wpa_supplicant (`wifi.wpaie=0` turns it
  off). To prove it either way, the chord prints `WF H` lines **last**: the
  connect's SSID, the engine IE, the IE the firmware really sent
  (`assoc_req_ies`, read after the first EAPOL TX), the first message 1 and
  message 2 frames. `tools/totoro/eapol_check.py LOG` (asks for the
  passphrase, never stores it) recomputes message 2's MIC and compares the
  IEs. Not done: power save
  (`SetPowerMode` is accepted and ignored, the chip stays at PM0),
  multicast filters, WEP and TKIP are untested, roaming.
- **Firmware** (CM11 `/system/etc/firmware/`, pulled read-only to
  `rom/donor/`, never into git): `bcm4330_sta.bin` (212,209 bytes, MD5
  `effd13c0…`), `nvram.txt` (1,229 bytes, MD5 `53aae626…`);
  `bcm4330_aps.bin` is the access-point build. Android loads them with
  `bcmdhd.ko` (`drivers/net/wireless/bcmdhd`, the protocol reference:
  SDPCM framing over SDIO function 2, BDC/CDC ioctls). Firmware blobs stay on the Android `/system`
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
