# Wi-Fi scan on the S5360 Symbian port: BCM4330 escan -> Nokia 5800 WLAN engine frames

> **Provenance (2026-11-22):** part A from the Linux 2.6.35 Samsung `bcmdhd` sources (file:line throughout;
> struct offsets checked by compiling the headers with gcc); part B from read-only disassembly of the Nokia 5800's
> `WlmServerSrv.dll` (addresses throughout; no WLAN engine source was available). No code is copied. Not yet
> tested on the handset; the "open risks" section lists what the first run must confirm.

Read-only research, 2026-11-22. Sources:
- `bcmdhd` = `~/linux-ref-kernel/drivers/net/wireless/bcmdhd/` (Samsung 2.6.35 tree). Line numbers are cited as `file:line`.
- Engine = `WlmServerSrv.dll` in RM-356 31.0.101 `core-flat.img`, Thumb. Addresses are absolute ROM addresses. The disassembly is regenerated with qembian `tools/xipdis.py` (not kept).
- No WLAN engine source (`core_frame_*`, `wlanengine`) exists anywhere on the WSL filesystem (`find / -iname '*core_frame*'` found nothing), so part B comes from disassembly.

The CDC/SDPCM framing is the one already specified in `docs/drivers/bcm4330-download.md` section 7.
- CDC header: `{u32 cmd; u32 len; u32 flags = (reqid<<16)|(ifidx<<12)|(set?2:0); u32 status}`, little-endian.
- An iovar buffer is `"name\0" + params` (`bcm_mkiovar`, bcmutils.c:1681-1697).
- SET is `cmd 263` (`WLC_SET_VAR`). GET is `cmd 262`. A plain ioctl puts its payload directly after the CDC header.

---

## A. Firmware side (BCM4330 FW 5.90.100.250)

### A0. Struct packing (important)
`wlioctl.h:82-83` opens a packed section, but `wl_bss_info_t`, `wl_scan_params_t`, `wl_escan_params_t` and `wl_escan_result_t` carry **no `BWL_POST_PACKED_STRUCT`**. On GCC only `BWL_POST_PACKED_STRUCT` (`__attribute__((packed))`) packs a struct (packed_section_start.h). These structs are therefore **naturally aligned**.

I compiled the declarations with gcc (a throwaway `offsetof` program). The results below are consistent with `WL_SCAN_PARAMS_FIXED_SIZE 64` (wlioctl.h:209).

The event structs (`wl_event_msg_t`, `bcmeth_hdr_t`, `ether_header`) **are** packed (bcmevent.h:56-91, bcmeth.h:69-77, ethernet.h:99-103).

### A1. Init ioctl/iovar sequence (`dhd_preinit_ioctls`, dhd_linux.c:2930-3241)

What dhd does, in order:

| # | dhd_linux.c | op | payload | needed? |
|---|---|---|---|---|
| 1 | 2980-2988 | GET `cur_etheraddr` (len 256) | `"cur_etheraddr\0"` | **yes**: reply bytes 0..5 = our MAC (give it to unit 0 DoControl(0) and to the engine) |
| 2 | 3016-3031 | SET `apsta`=1 (only for `_p2p` firmware names / op_mode 4) | | **no**, STA only |
| 3 | 3064-3070 | SET `country` (`wl_country_t` {char abbrev[4]; int32 rev; char ccode[4]}, wlioctl.h:449) only if a ccode is configured | | no (nvram `ccode` is the default) |
| 4 | 3073 | SET `assoc_listen` u32 = `LISTEN_INTERVAL` 10 (wlioctl.h:1375) | | later (assoc) |
| 5 | 3078 | `WLC_SET_PM` (86) u32 = `PM_FAST` 2 (wlioctl.h:1371-1373) | | use **0 (PM_OFF)** for bring-up |
| 6 | 3081 | SET `bus:txglomalign` u32 32 | | optional |
| 7 | 3085 | SET `bus:txglom` u32 0 | | **yes, recommended**: keeps rx glomming (SDPCM channel 3) off |
| 8 | 3089 | SET `bcn_timeout` u32 4 | | later |
| 9 | 3092 | SET `assoc_retry_max` u32 3 | | later |
| 10 | 3123-3128 | GET `event_msgs` (buffer `"event_msgs\0"` + 16 bytes) | | **yes** |
| 11 | 3131-3176 | SET `event_msgs` (OR in bits) | | **yes** |
| 12 | 3178 | `WLC_SET_SCAN_CHANNEL_TIME` (185) u32 40 (`DHD_SCAN_ACTIVE_TIME`, dhd.h:86) | | recommended |
| 13 | 3180 | `WLC_SET_SCAN_UNASSOC_TIME` (187) u32 40 (2946) | | recommended |
| 14 | 3182 | `WLC_SET_SCAN_PASSIVE_TIME` (258) u32 130 (dhd.h:87) | | recommended |
| 15 | 3192-3216 | ARP offload / pkt filter | | no |
| 16 | 3220 | **`WLC_UP` (2)** u32 0 | | **yes** |
| 17 | 3228 | GET `ver` | | (already works) |

Other code paths:
- **`WLC_SET_INFRA` (20)** u32 1 is issued by cfg80211 on interface-type change (wl_cfg80211.c:6301), not in preinit. **Set it**, value 1 = BSS/infra.
- `mpc`: cfg80211 sets 0 when going AP or connecting and 1 otherwise (wl_cfg80211.c:924, 1002, 3533...). Optional. Use 0 to keep the radio up.
- `roam_off` u32 (dhd_linux.c:564-587): **set 1 later**, because the Nokia engine does its own roaming (roam scan in part B4).

**Minimal set for scan:** 1 -> 7 -> 10 -> 11 -> 12-14 -> 16 -> `WLC_SET_INFRA` 1 -> `WLC_SET_PM` 0.

**Extra for association later:** `roam_off` 1, `assoc_listen`, `bcn_timeout`, `mpc` 0.

#### Exact CDC bodies (everything after the 16-byte CDC header, little-endian)
```
GET cur_etheraddr  cmd 262 len 256 flags (id<<16)
    63 75 72 5f 65 74 68 65 72 61 64 64 72 00  + zeros to 256      -> reply data[0..5] = MAC
SET bus:txglom=0   cmd 263 len 15 flags (id<<16)|2
    62 75 73 3a 74 78 67 6c 6f 6d 00  00 00 00 00
GET event_msgs     cmd 262 len 27 flags (id<<16)
    65 76 65 6e 74 5f 6d 73 67 73 00  + 16 x 00                  -> reply data[0..15] = current mask
SET event_msgs     cmd 263 len 27 flags (id<<16)|2
    65 76 65 6e 74 5f 6d 73 67 73 00  m0 m1 ... m15
WLC_SET_SCAN_CHANNEL_TIME cmd 185 len 4 flags |2 : 28 00 00 00   (40)
WLC_SET_SCAN_UNASSOC_TIME cmd 187 len 4 flags |2 : 28 00 00 00   (40)
WLC_SET_SCAN_PASSIVE_TIME cmd 258 len 4 flags |2 : 82 00 00 00   (130)
WLC_UP        cmd 2  len 4 flags |2 : 00 00 00 00
WLC_SET_INFRA cmd 20 len 4 flags |2 : 01 00 00 00
WLC_SET_PM    cmd 86 len 4 flags |2 : 00 00 00 00   (PM_OFF; dhd uses 02 = PM_FAST)
SET mpc=0      cmd 263 len 8  : 6d 70 63 00 00 00 00 00
SET roam_off=1 cmd 263 len 13 : 72 6f 61 6d 5f 6f 66 66 00 01 00 00 00
```
dhd sends GETs with `len` = its whole buffer (`sizeof(iovbuf)` = 28 at dhd_linux.c:2934). Any `len` >= 27 works.

#### event_msgs bit numbering
`WL_EVENTING_MASK_LEN` is 16 (wlioctl.h:1555). `setbit(a,i)` is `a[i/8] |= 1<<(i%8)` (bcmutils.h:565), so event *i* is byte `i>>3`, bit `i&7`. Event ids are in bcmevent.h:96-187.

dhd's set (3131-3161) plus ESCAN, as bytes to **OR** into the mask read back by GET:
```
byte0 = 0x6B  (0 SET_SSID, 1 JOIN, 3 AUTH, 5 DEAUTH, 6 DEAUTH_IND)
byte1 = 0x1F  (8 ASSOC_IND, 9 REASSOC, 10 REASSOC_IND, 11 DISASSOC, 12 DISASSOC_IND)
byte2 = 0xBF  (16 LINK, 17 MIC_ERROR, 18 NDIS_LINK, 19 ROAM, 20 TXFAIL, 21 PMKID_CACHE, 23 PRUNE)
byte3 = 0x04  (26 SCAN_COMPLETE)
byte4 = 0x10  (36 JOIN_START)
byte5 = 0x40  (46 PSK_SUP)
byte8 = 0x20  (69 ESCAN_RESULT)       <- required for escan
byte10= 0x60  (85 ASSOC_REQ_IE, 86 ASSOC_RESP_IE)
others 0x00
```
The scan-only minimum is 26 (byte3 0x04) and 69 (byte8 0x20).

### A2. escan request (`wl_run_escan` wl_cfg80211.c:1343-1403, `wl_scan_prep` 1147-1244)

Constants:
- `ESCAN_REQ_VERSION` = 1 (wlioctl.h:266).
- `WL_SCAN_ACTION_START` 1, `_CONTINUE` 2, `_ABORT` 3 (wlioctl.h:215-217).
- dhd uses `sync_id` 0x1234 (1391).
- Size = `WL_SCAN_PARAMS_FIXED_SIZE (64) + OFFSETOF(params) (8)` = **72**, plus `2*n_channels` (rounded up to an even count), plus `36*n_ssids` (1349, 1373-1380).

`wl_escan_params_t` (offsets from gcc, natural alignment):

| off | size | field | broadcast active scan value |
|---|---|---|---|
| 0x00 | 4 | version | 01 00 00 00 |
| 0x04 | 2 | action | 01 00 (START) |
| 0x06 | 2 | sync_id | 34 12 |
| 0x08 | 4 | params.ssid.SSID_len | 00 00 00 00 (0 = broadcast) |
| 0x0C | 32 | params.ssid.SSID | 00 x32 |
| 0x2C | 6 | params.bssid | ff ff ff ff ff ff (1157) |
| 0x32 | 1 | params.bss_type | 02 (`DOT11_BSSTYPE_ANY`, 802.11.h:1520) |
| 0x33 | 1 | params.scan_type | 00 active (`DOT11_SCANTYPE_ACTIVE` 0) / 01 passive (802.11.h:1521-1522; `WL_SCANFLAGS_PASSIVE` 0x01, wlioctl.h:189) |
| 0x34 | 4 | params.nprobes | ff ff ff ff (-1 = firmware default) |
| 0x38 | 4 | params.active_time | ff ff ff ff (-1 = use `WLC_SET_SCAN_CHANNEL_TIME`) |
| 0x3C | 4 | params.passive_time | ff ff ff ff |
| 0x40 | 4 | params.home_time | ff ff ff ff |
| 0x44 | 4 | params.channel_num | `(n_ssids<<16) | n_channels` (1241-1243); 0 = all channels |
| 0x48 | 2*n | params.channel_list[] | chanspec u16 per channel |
| roundup4 | 36*k | extra `wlc_ssid_t` list (1222-1236) | only when n_ssids > 0 |

The CDC body is `SET cmd 263, len 78`: `65 73 63 61 6e 00` ("escan\0") followed by the 72 bytes above.

For a directed scan, put the SSID in params.ssid (len + bytes) and leave `channel_num` = 0. That is the classic single-SSID form; the n_ssids list is for several SSIDs.

**Chanspec for a channel list.** This tree uses the old format (bcmwifi.h:48-66):
- Formula: `ch | WL_CHANSPEC_BAND_2G 0x2000 | WL_CHANSPEC_BW_20 0x0800 | WL_CHANSPEC_CTL_SB_NONE 0x0300` = **`0x2B00 | ch`** (built like 1190-1210).
- `bcmwifi_channels.h:129-170` is the newer 11ac format. It is **not** used by this firmware or driver.

**Abort.** cfg80211 aborts with **`WLC_SCAN` (50)**, not escan action 3: a `wl_scan_params_t` of 66 bytes with `nprobes`=1, `active_time`=`passive_time`=-1, `home_time`=10, `channel_num`=1 and `channel_list[0]` = 0xFFFF (wl_cfg80211.c:3140-3166, 3170-3189).

Events to enable: **69** (`WLC_E_ESCAN_RESULT`). 26 is only needed for the classic path.

cfg80211 arms an 8 s scan watchdog (`WL_SCAN_TIMER_INTERVAL_MS` 8000, wl_cfg80211.h:133). Do the same and abort if no final event arrives.

### A3. Event frames on SDPCM channel 1

The SDPCM payload starts at `doff`. Event frames carry a BDC header: `dhd_prot_hdrpull` is applied to every non-glom data/event frame (dhd_sdio.c:4281, 3682).

**1. BDC header**, 4 bytes (`struct bdc_header`, bcmcdc.h:114-119; `dhd_prot_hdrpull` dhd_cdc.c:2370-2437):

| byte | field | meaning |
|---|---|---|
| 0 | flags | bits 7..4 = version, must be **2** (`BDC_PROTO_VER`, so 0x2X). Version 1 is accepted with dataOffset forced to 0 (2395-2401). bit2 = SUM_GOOD, bit3 = SUM_NEEDED, bits1..0 = pad |
| 1 | priority | & 7 = 802.1D priority (2410) |
| 2 | flags2 | bits 3..0 = interface index (2389) |
| 3 | dataOffset | in **32-bit words**: skip `4*dataOffset` more bytes after the 4-byte header (2414-2436). Normally 0; nonzero only with proptxstatus TLVs |

**2. Ethernet header** at `doff + 4 + 4*dataOffset`: DA[6], SA[6], ether_type big-endian at +12. Events have ether_type **0x886C** (`ETHER_TYPE_BRCM`, ethernet.h:68; check at dhd_linux.c:1504).

Offsets below are from the start of the Ethernet header (`bcm_event_t`, bcmevent.h:86-91, packed).

**3. `bcmeth_hdr_t`**, 10 bytes (bcmeth.h:69-77), **big-endian**:
- +14 subtype u16 = 0x8001 (`BCMILCP_SUBTYPE_VENDOR_LONG`, bcmeth.h:53)
- +16 length u16
- +18 version u8 = 0
- +19 oui[3] = **00 10 18** (`BRCM_OUI`, 802.11.h:1625; checked at dhd_common.c:975)
- +22 usr_subtype u16 BE = **0x0001** (`BCMILCP_BCM_SUBTYPE_EVENT`; checked at dhd_common.c:981)

**4. `wl_event_msg_t`** (v2, bcmevent.h:70-83), 48 bytes. All multi-byte fields are **big-endian** (`wl_event_to_host_order`, dhd_common.c:1126-1138; `ntoh32_ua` at 992-996).

| eth off | evt off | field |
|---|---|---|
| +24 | 0 | version u16 (`BCM_EVENT_MSG_VERSION` 2, bcmevent.h:43) |
| +26 | 2 | flags u16 |
| +28 | 4 | **event_type u32** |
| +32 | 8 | **status u32** |
| +36 | 12 | reason u32 |
| +40 | 16 | auth_type u32 |
| +44 | 20 | **datalen u32** |
| +48 | 24 | addr[6] |
| +54 | 30 | ifname[16] |
| +70 | 46 | ifidx u8 |
| +71 | 47 | bsscfgidx u8 |
| **+72** | | **event data** (`*data_ptr = &pvt_data[1]`, dhd_common.c:986), `datalen` bytes |

**5. Event data for `WLC_E_ESCAN_RESULT` (69)**. The data is in **dongle-native little-endian** (`dtoh16`/`dtoh32` in `wl_escan_handler`, wl_cfg80211.c:5651-5820). `wl_escan_result_t` (wlioctl.h:277-283):
- +0 buflen u32
- +4 version u32 (109)
- +8 sync_id u16
- +10 bss_count u16
- +12 `wl_bss_info_t`

Status values (bcmevent.h:200-215) and how dhd handles them:
- **8 `WLC_E_STATUS_PARTIAL`**: exactly one BSS per event. dhd rejects `bss_count != 1` (5689) and requires `bi->length == buflen - 12` (`WL_ESCAN_RESULTS_FIXED_SIZE` 12, 5698-5702).
- **0 SUCCESS**: scan complete (5764-5780).
- **4 ABORT**: aborted (5782-5798).
- **Anything else** (1 FAIL, 2 TIMEOUT, 3 NO_NETWORKS, 9 NEWSCAN, 12 SUPPRESS, 13 NOCHANS, 15 CS_ABORT, 16 ERROR): treated as abort and end of scan (5800-5817).

Do not parse the data of the final event.

**De-duplication.** The firmware reports the same BSS more than once (several probes, several channels). dhd de-duplicates on BSSID + band + SSID and keeps the max RSSI when both reports are on-channel (`flags & 0x02` = `WLC_BSS_RSSI_ON_CHANNEL`) (5729-5755). Do the same.

**Robustness tip.** A `wl_event_msg_t` v1 (no ifidx/bsscfgidx, 46 bytes) would move the data to +70. dhd assumes +72. Also check `version == 2` at +24.

### A4. `wl_bss_info_t` (version 109, wlioctl.h:124-158; natural alignment, gcc-verified)

| off | size | field | notes |
|---|---|---|---|
| 0x00 | 4 | version | 109 (`WL_BSS_INFO_VERSION`) |
| 0x04 | 4 | length | bytes of this record **including IEs**; the next record starts at `bi + length` |
| 0x08 | 6 | BSSID | |
| 0x0E | 2 | beacon_period | TU |
| 0x10 | 2 | capability | 802.11 capability field (`DOT11_CAP_ESS` 0x1, IBSS 0x2, PRIVACY 0x10, SHORT 0x20, SHORTSLOT 0x400; 802.11.h:1093-1104) |
| 0x12 | 1 | SSID_len | |
| 0x13 | 32 | SSID | |
| 0x33 | 1 | (pad) | |
| 0x34 | 4 | rateset.count | |
| 0x38 | 16 | rateset.rates | 500 kbps units, bit7 = basic |
| 0x48 | 2 | chanspec | |
| 0x4A | 2 | atim_window | |
| 0x4C | 1 | dtim_period | |
| 0x4D | 1 | (pad) | |
| 0x4E | 2 | RSSI | int16, **dBm** |
| 0x50 | 1 | phy_noise | int8, dBm |
| 0x51 | 1 | n_cap | |
| 0x52 | 2 | (pad) | |
| 0x54 | 4 | nbss_cap | |
| 0x58 | 1 | ctl_ch | control channel (nonzero for HT40 BSS) |
| 0x59 | 3 | (pad) | |
| 0x5C | 4 | reserved32 | |
| 0x60 | 1 | flags | bit1 = RSSI measured on-channel |
| 0x61 | 3 | reserved | |
| 0x64 | 16 | basic_mcs | |
| 0x74 | 2 | **ie_offset** | from the start of bss_info, normally 128 |
| 0x76 | 2 | (pad) | |
| 0x78 | 4 | **ie_length** | |
| 0x7C | 2 | SNR | int16, **109 only** |
| 0x7E | 2 | (pad) | sizeof = 128 |

- **v108** (`wl_bss_info_108_t`, wlioctl.h:89-122) is identical up to `ie_length` and has no SNR (sizeof 124).
- **v107** is not defined in this tree. From memory it has the same fields up to `rateset`/`chanspec`/`atim`/`dtim`/`RSSI`/`phy_noise` and lacks the 802.11n fields and `ie_offset`/`ie_length` (IEs at +sizeof(struct)). **Unverified.**
- Always use `ie_offset`/`ie_length`, never assume 128.
- **Channel**: `ch = ctl_ch ? ctl_ch : (chanspec & 0xFF)` (wl_cfg80211.c:4394-4395; `CHSPEC_CHANNEL` bcmwifi.h:88). The BCM4330 here is 2.4 GHz only; `ch <= 14` means 2.4 GHz (`CH_MAX_2G_CHANNEL`, bcmwifi.h:44; 4397).
- **RSSI**: dBm, int16 (`signal = rssi*100` mBm, 4434).

How dhd builds the cfg80211 frame (`wl_inform_single_bss`, 4368-4433):
- Type is probe response when the scan was active, beacon when passive (4403-4410).
- timestamp = 0 (4411), beacon_int = `beacon_period`, capab = `capability` (4412-4413).
- Then the IE blob copied from `(u8*)bi + ie_offset`, `ie_length` (4416-4420).
- The IE blob is the AP's own IEs (SSID, rates, DS, RSN/WPA, WMM...).

### A5. Fallback: classic scan
1. `WLC_SET_PASSIVE_SCAN` (49) u32 0 = active (wl_cfg80211.c:1657-1659).
2. `WLC_SCAN` (50) SET with just a `wlc_ssid_t` (36 bytes: u32 len + 32 bytes; len 0 = broadcast) (wl_cfg80211.c:1664-1665). A full `wl_scan_params_t` (>= 64 bytes, same layout as escan +8) is also accepted (abort path 3186).
3. Wait for event **26 `WLC_E_SCAN_COMPLETE`**, status 0. It is enabled in the mask (dhd_linux.c:3151; cfg80211 handler at wl_cfg80211.c:5244).
4. GET `WLC_SCAN_RESULTS` (51) with buffer[0..3] = `buflen` (LE u32) (wl_iw.c:2891-2892). The reply is `wl_scan_results_t` {buflen, version, count, bss_info[]} (wlioctl.h:232-237): the header is 12 bytes and the first bss_info is at +12. Walk by `bi->length`. wl_iw rejects version != 109 (wl_iw.c:2900).

Size limit:
- The host sends at most `CDC_MAX_MSG_SIZE` = 1518 bytes of the request (dhd_cdc.c:88-99), but `cdc.len` tells the dongle the full buffer size.
- dhd allows up to `WLC_IOCTL_MAXLEN` 8192 (wlioctl.h:819; dhd_cdc.c:296-299). The reply arrives as one SDPCM control frame of up to 16 + 8192 bytes, so the control-read path must handle multi-block reads (bcm4330-download.md §7 step 5).
- With about 300-500 bytes per BSS, 8 KB holds roughly 15-25 APs. More are lost or the call fails with BUFTOOSHORT.
- So escan is preferred.

---

## B. Engine side (WlmServerSrv.dll, RM-356 31.0.101)

### B1. Received scan-result frame

**RX path.**
- The RX loop at 0x82337ed2 calls the callback with `(type@0, len@4, data@+0xa, (u8)RCPI@+0x600)`. The RCPI is **truncated to 8 bits** (0x82337edc/e2). UP is not used.
- Type mapping at 0x82338e44: buffer type 2 -> dot11.
- Then `core_server_c::receive_frame` 0x82320810 is called with the length cut to u16 (0x8233746c).
- With a frame handler registered (server+0x2fc), the frame is wrapped by `core_frame_dot11_c::instance` 0x8232a8d4 and handed to the handler as (frame, rcpi) (0x8232089e-0x823208a8).

**802.11 header.**
- A **full 24-byte MAC header is required**: `core_frame_dot11_c` rejects shorter frames (0x8232a8dc).
- The scan handler (0x8232145e) accepts only `FC byte0 & 0xFC` == **0x80 (beacon)** or **0x50 (probe response)** (0x8232146e/0x82321478). The beacon parser checks the same at 0x8232c070/7a.
- There is **no DA check, no SA==BSSID check, and no RCPI threshold**.
- The BSSID position depends on ToDS/FromDS (0x8232aa32). Use **ToDS=FromDS=0 -> BSSID = addr3** (+16).

**Fixed fields** (`core_frame_beacon_c::instance` 0x8232bffc):
- Minimum length is **36 = 24 + 12** (0x8232c008).
- Timestamp is 8 bytes at body+0 (0x8232c0a6), beacon interval u16 at body+8 (0x8232c0c6), capability u16 at body+10 (0x8232c0d4). IEs start at body+12 (0x8232c0e2).

**IE walk** (0x8232aad8/0x8232aaa2):
- Each IE needs at least 2 bytes and `len+2` must fit in the remaining data (0x8232ac16/0x8232ac68).
- **The first malformed IE silently ends the walk.**

**Required IEs.** None is mandatory for parsing (`core_ap_data_c::instance` 0x823283d4 fails only if the beacon parser fails), but in practice:
- **SSID IE (0)**: the first one is used. A length over 32 is ignored (0x8232ace8). If absent, the SSID is empty (0x8232878c).
- **DS Parameter Set (3) with length exactly 1** is **the only source of the channel number** (0x8232ad7c; getter 0x82328252 returns 0 if missing). The driver's channel is not used.
  - Channel 0 is skipped when building channel lists (0x8232c92c).
  - Under the FCC region (settings +0x80 == 16), APs on channel 0 or 12-13 are dropped (0x823214c2 / 0x82327e64).
  - **Always include IE 3.**
- Supported rates (1) and extended rates (50) are not needed for listing but are used for join and the rate policy (0x82329b36-0x82329b44, 0x823211ea). Include them.
- Also parsed:
  - RSN 0x30 (0x82328384, 0x8232ae9a)
  - WPA vendor IE 00:50:F2/1 (0x82328334, 0x8232b246)
  - WMM parameter (0x823281a2, 0x8232b5cc; U-APSD 0x8232b63c)
  - Country 7 (0x823281f0/0x823282b0)
  - QBSS load 11 (0x8232873a)
  - WSC (0x823286ec)

**Capability bits used:** ESS bit0 (0x82328634), Privacy bit4 (0x823285fe; combined with RSN/WPA to decide the security mode), short preamble bit5 (0x8232860c), short slot bit10 (0x82328620).

**Maximum length.** There is no explicit cap (u16 length). The RX buffer data area is 0xa..0x5fc (1522 bytes); WlanPkt's data-path check is 1514. **Keep frames <= 1514.**

**Scan list.**
- The key is BSSID + SSID.
- Within one scan, a **probe response stored first is kept**; a beacon entry is overwritten by later frames (0x8232c424-0x8232c438). The same BSSID with a new SSID can replace a beacon entry (0x8232c498).
- Entries carry a timestamp and age out (0x8232c51c).
- The client entry format is `{u32 rcpi; u32 0; u32 frame_len; whole 802.11 frame}` (0x823292c6). Clients (and Connect +0x3c) reuse the raw frame, so it must look real.

**RCPI.**
- Stored as u8 per AP (0x823283fe).
- The engine converts with `RSS = 110 - rcpi/2`: 0x823390a0-0x823390a6 and 0x82331d3a-0x82331d44 (dBm = -(110 - rcpi/2)).
- **Write `RCPI = clamp(2*(RSSI_dBm + 110), 0, 220)` into buffer +0x600.** Example: -60 dBm -> 100.
- No minimum-RCPI filter is applied for listing.

**Scan completion and ordering** (scan operation `next_state` 0x8232157a; raw jump table at 0x8232158e):
- **State 3** sends the Scan OID and moves to state 4.
- **State 4** runs **only after the Scan OID request (req 3) completes**. Only then does it register the frame handler and the event handler (0x8232162c).
- **Indication 11 -> core event 9** (0x8233885e, table 0x82338866). Event 9 in state 4 (handler 0x82321a38) unregisters the handlers and goes to state 5. Event 9 in state 6 goes to state 7.
- `core_server notify` (0x82320a14) **drops** event 9 if no handler is registered.
- **Required order:**
  1. Complete the Scan OID with KErrNone as soon as the firmware accepted the scan.
  2. Deliver all result frames.
  3. Deliver indication 11.
- **Consequences:**
  - Frames delivered before the OID completion is processed are ignored.
  - An indication 11 delivered before then is lost, and the scan hangs in state 4.
  - Frames delivered after 11 are ignored.
- The frame-RX AO and the indication AO are separate. Complete the RX request with the frames first, and complete the indication only after the engine has re-issued RX request 1 (proof it consumed the buffers).
- There are only 30 RX buffers. With more results, deliver them in batches across successive RX requests before sending 11.
- **State 5** (0x8232163c): when the region is unknown, the scan is broadcast, and the "passive all channels" flag is set, it issues a **second Scan OID with mode 1 (passive)** over the channels the region does not allow, with the passive times (0x8232165c-0x823216b8). The driver must handle a second scan per user scan in the same way: complete the OID, send frames, then send 11.
- State 9 (0x8232177c) builds the results; state 10 adds the associated AP; state 11 is done.

**StopScan (OID 0x0C000003).**
- Only the roam scan sends it (0x823273e8 -> `CWlmDriverIf` 0x82336da6 -> 0x82337656).
- The roam handler (0x82327402, table 0x82327246) accepts either order. **The driver must both complete the StopScan request and send indication 11** for the aborted scan.
- Map StopScan to the escan abort (A2) and send 11 when the firmware's ABORT/SUCCESS event arrives.
- A user cancel of a normal scan (0x823219d4 -> 0x82320e04) does not send StopScan.

### B2. Scan OID contents in practice (wrapper 0x823375f2, caller `CWlmDriverIf::scan` 0x82336d58)

**+4 mode** (0x8233861a: 0 -> 0, otherwise 1):
- **0 = active.** Used by the normal and roam scans; the roam scan is mode 0 with a directed SSID (0x823272a8).
- **1 = passive.** Used by the second scan at 0x823216b4. It selects the passive dwell times at settings +36/+40 (0x823215ae-0x823215c2).

**+8 SSID:** `{u32 len; u8[32]}`. Length 0 = broadcast (0x82321652, 0x82321814).

**+0x30 channel set:** 32 bytes copied 1:1 (0x82338dbc).
- Byte 0 is a band mask; **bit0 = 2.4 GHz**.
- **Bytes 1-2 are an LE u16 where bit (n-1) = channel n**, for channels 1..13 (0x8232c92c, 0x82327ea2).
- Bytes 3-5 (4.9 GHz) and 6-31 (5 GHz) are 0.
- Region filtering: channels 1..13, or 1..11 for FCC (0x82327e64).

**+0x50 / +0x54 min/max channel time** come from core settings: +28/+32 for active, +36/+40 for passive.
- WlanDeviceSettings defaults (0x8231c098) suggest active 7/30 and passive 110/110, units probably TU/ms.
- The mapping from CenRep to core settings is unverified.
- `get_available_iaps` uses a hard-coded 210/210 (0x82321f92).

**+0x2c scan rate:** settings +0x14, passed through. **+0x58 split scan:** 1 when settings +0x0c != 0, probably "connected" (unverified).

**Mapping to escan:**

| Scan OID field | escan field |
|---|---|
| mode | `scan_type` (0 / 1) |
| SSID len/bytes | `params.ssid` |
| bitmap bit n-1 | `channel_list` += `0x2B00 | n`, `channel_num` = count (0 = all) |
| max channel time | `active_time` (mode 0) or `passive_time` (mode 1), in ms; or -1 to use the firmware defaults set in A1 |

Ignore rate and split.

---

## C. Conversion recipe: escan bss_info -> 5800 RX buffer (type 2)

```
buf+0x000 u32 = 2                          (802.11 frame)
buf+0x004 u32 = L                          (frame length, <= 1514)
buf+0x008 u16 = 0
buf+0x00a frame:
  +0  FC        50 00   (probe resp; use 80 00 for passive scans; both accepted)
  +2  duration  00 00
  +4  addr1/DA  ff ff ff ff ff ff   (or our MAC)
  +10 addr2/SA  BSSID
  +16 addr3     BSSID              (ToDS=FromDS=0 -> engine reads BSSID here)
  +22 seq ctl   00 00
  +24 timestamp 8 x 00             (dhd also sends 0)
  +32 beacon interval LE16 = bi.beacon_period (bi+0x0E)
  +34 capability      LE16 = bi.capability   (bi+0x10)
  +36 IEs: copy (u8*)bi + ie_offset (bi+0x74), ie_length (bi+0x78), validated:
       walk TLVs, stop at the first IE whose len+2 overruns -> drop the tail;
       if no IE 0: insert 00 <SSID_len> <bi.SSID> first (len <= 32);
       if no IE 3 with len 1: append 03 01 <ch>, ch = ctl_ch ? ctl_ch : chanspec & 0xFF;
       if no IE 1: optionally synthesize from bi.rateset (count<=8 in IE 1, rest in IE 50);
       truncate whole IEs so that 24+12+IEs <= 1514.
buf+0x5fc u32 = 0
buf+0x600 u32 = clamp(2*(bi.RSSI + 110), 0, 220)   (RSSI = int16 at bi+0x4E)
```
Driver flow per engine Scan OID:
1. Validate and convert the OID to escan params.
2. SET `escan`.
3. On a CDC success reply, complete req 3 with KErrNone. On error, complete it with that error and send no indication.
4. Collect `PARTIAL` results, de-duplicated by BSSID+SSID with max RSSI.
5. On SUCCESS, ABORT or another final status, deliver the frames in batches of at most 30 through RX request 1.
6. After the engine re-arms RX, complete indication request 0 with **11**.
7. If no final event arrives within about 8 s, abort the scan and send 11 anyway.

StopScan: send the `WLC_SCAN` abort (A2), complete the StopScan OID, and send 11 when the final event arrives (or right away if no scan was running).

---

## Open risks
1. **escan support in this firmware.** "WFD" builds are the cfg80211/P2P builds that the Samsung tree uses with escan, so it is likely, but unverified on the handset. Probe it with a GET of `escan` or just try the SET. A BCME_UNSUPPORTED (-23) status means falling back to A5.
2. **wl_event_msg_t version.** The tree says v2 (48 bytes, data at +72). Check `version` at eth+24 and `datalen`: `eth_len == 72 + datalen` is expected.
3. **Natural vs packed alignment.** Inferred from the headers and gcc. A dongle built with `__packed` would differ, but brcmfmac uses the same 128-byte layout with `ie_offset` at 0x74. Verify on the first result: `version == 109` and `ie_offset == 128`.
4. **Event ordering between the engine's AOs** (indication vs frame RX). The batching and "wait for RX re-arm" rule is an inference from the state machine. If the engine takes 11 before consuming frames, results are lost silently.
5. **Second passive Scan OID** (state 5) and **FCC region** filtering of channels 12/13 depend on CenRep and region detection (country IE). Results on channels 12/13 may disappear under FCC.
6. **Dwell-time units and CenRep mapping are unverified.** Passing -1 (firmware defaults) is the safe start.
7. **RCPI scale.** The engine's `110 - rcpi/2` was verified at two places. Values above 220 are not meaningful, and the u8 truncation at 0x82337edc means values above 255 wrap.
8. **Engine "adaptation" vslot 5 (server+0x334)** sees every frame first. What it does with beacons was not traced.
9. **Directed scans** for hidden SSIDs: the firmware puts the probed SSID in bi.SSID, but the AP's beacon IE 0 may be empty (zero length). Replace an empty/zero SSID IE with bi.SSID when the scan was directed, or the engine's SSID filter (0x8232c7c4) drops it.
