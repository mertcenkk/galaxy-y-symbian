# The modem CPU (CP) and its IPC shared memory

Goal: real cellular service (registration, signal bars, later calls/SMS/data) by talking to the BCM21553's
own modem CPU instead of qembian's canned ISI modem. The CP runs Broadcom's closed GSM/WCDMA stack; we only
need the AP side of the link: IPC (shared-memory FIFOs + software interrupts) → RPC (XDR messages) → CAPI2
(the modem API). Linux reference, read only (GPL, never copied in): `~/linux-ref-kernel`
`drivers/staging/bcm21553/drivers/char/brcm/` `fuse_ipc`, `fuse_rpc`, `fuse_ril` (KRIL, CAPI2), `fuse_at`.

## Who starts the CP

- The bootloader loads the CP image from NAND `modem` (mtd4) into RAM; the image starts at
  **`0x80300000`** (`CP_START_ADDR`): an ARM vector table (`e59ff024` x8), marker **`0xBABEFACE` at +0x20**,
  then CP code (`intc/cp/w_irqctrl.c` assert strings).
- The **Android kernel** starts it at init (`cpu-bcm21553.c bcm21553_start_cp`, 0.2 s after boot): clears the
  IPC shared memory, clears the AP/DSP shared area, writes `CP_START_ADDR` to the CP boot page
  (`0xFFFF0000 + 0x20`), sets `SYSCFG_IOCR3_TWIF_ENB` (`SYSCFG_CP_START`), writes 0 to INTC `+0x38`.
- `ipcs_module_init` (4.26 s) finds the CP already initialised (`readyChkCnt=0`) and configures the AP side;
  RPC and KRIL follow at once (`RPC_Init: cpReady:1`), even in CWM, where `rild` does not run.
- Symbian always comes up by kexec from that kernel (dual boot, `symbian_boot.sh`), so **the CP is already
  running and configured when our kernel starts**. Our bootstrap keeps `0x80000000-0x815FFFFF` out of EKA2
  RAM (`bootstrap/totoro.inc`).

## Shared memory: `0x81400000`, 2 MB (`CONFIG_DPRAM` is off)

Control block (32-bit LE words; CPU id CP = 1, AP = 2, array index = id - 1, so [0] = CP, [1] = AP).
Snapshot under CWM 2026-11-27 (`rom/device-backup/2026-11-27-ipc/`, gitignored), unchanged over 2 s:

| Off | Field | CWM value |
|---|---|---|
| 0x00 | power-saving info (6 words) | 0 |
| 0x18 / 0x1C | `Initialised[CP / AP]`: `0x12345678` initialised, `0x12344321` configured | both configured |
| 0x20 / 0x24 | `CrashCode` (0 = running; `CAST`, `CDAB`, ... codes), `CrashDump` | 0 / 0 |
| 0x28 / 0x2C | `Allocated[CP / AP]`: CP pools grow down from 2 MB, AP pools up from the block | `0x1a72bc` / `0x26ec0` |
| 0x30 / 0x34 | `CurrentBuffers[CP / AP]` | `0x140` / `0x20` |
| 0x38 | `Fifos[CP].Send`: messages **AP -> CP** {read, write, count, hwm, 1024 buffer offsets} (0x1010 bytes); AP writes | `3a/3a/3a/1` |
| 0x1048 | `Fifos[CP].Free`: CP buffers the AP hands back; AP writes | `85/85/85/1` |
| 0x2058 | `Fifos[AP].Send`: messages **CP -> AP**; CP writes | `85/85/85/4` |
| 0x3068 | `Fifos[AP].Free`: AP buffers the CP hands back; CP writes | `3a/3a/3a/2` |

(Send FIFOs are indexed by the destination CPU, free FIFOs by the owner; an earlier version of this table had
the first and third swapped. Under CWM Linux had sent 0x3a requests and received 0x85 messages.)
| 0x4078 | 13 endpoints {cpu, delivery fn, flow fn, max header}: 1 Capi2App, 2 Capi2Cp, 3 PsCpData, 4 PsAppData, 5/6 log, 7/8 audio control, 9/10 CSD, 11/12 EEM | CP ones point into CP code (`0x803f84a9`), AP ones into Linux (`0xc03c91a0`) |
| 0x4148 | first / last pool | `0x1f8394` / `0x1a72bc` |

Non-zero areas: `0x0-0x5000` (control block), `0x16000-0x27000` (AP pools), `0x1a7000-0x200000` (CP pools).
So after the kexec the AP half of a configured link belongs to a kernel that no longer exists (its function
pointers and pool records); re-attaching means re-initialising the AP side as `IPC_Initialise` does (AP FIFOs
reset, `Initialised[AP]` = initialised, then configured, then ring the CP) without touching the CP's half.

Doorbells: AP -> CP is IRQ 94 (`IPC_A2C`), CP -> AP is IRQ 95 (`IPC_C2A`), both INTC software interrupts:
set by writing `1 << (irq & 31)` to the bank's SWIR (`+0x30` below IRQ 64, `+0x24` for 64..95, bank 2 at
INTC `0x08810000 + 0x180`), cleared through SICR (`+0x34` / `+0x28`). Raw status: bank ISR `+0x04`.

## Read-only probe in our kernel (`specific/totoro_cp.cpp`, 2026-11-27)

`cp.probe` (default 1). At boot: `totoro CP: image marker ..., IPC CP .. AP .., crash .., CP send r/w/count`.
Then once a second (timer, uncached reads only): the CP -> AP FIFO's WriteCount (0x2058; the first version
watched 0x38, the AP -> CP one, which was also unchanged) (does the CP send anything while
nobody on the AP side listens?), pending depth, crash code and handshake changes, and when IRQ 95 is first
seen raised. Reboot chord: `CP R` lines (summary, boot snapshot, last snapshot). Writes nothing.

**Handset result (2026-11-27, `docs/boot/logs/cp-1127-run1.log`, 201 s on the home screen):** CP image
marker present; at 17 ms both sides `configured`, crash 0; FIFOs CP send `19/19/19`, CP free `34/34/34`,
AP send `34/34/34`, AP free `19/19/19` (Linux had exchanged 25 CP / 52 AP messages before the kexec, all
consumed). Over 201 samples nothing changed: the CP sent nothing, IRQ 95 never raised, no crash. So the CP and
the shared memory survive into Symbian intact; the CP is quiet because nobody switched its radio on (`rild`
never ran), which also means silence does not prove it is listening: that needs a first request.

## Buffers, pools and RPC (from the snapshot, checked byte by byte)

- A FIFO slot is the SM offset of a **buffer header** (0x3C bytes): +0x08 its own offset (sanity tag), +0x0C its
  pool, +0x10 data area start (= buffer + 0x3C), +0x14 payload offset, +0x18 payload size, +0x1C header size (bytes
  just before the payload), +0x20 id, +0x28 status (0 free, 1 allocated, 2 sent), timestamps.
- A **pool record** (0x6C bytes, buffers follow it; stride 0x3C + max header + max data): +0x00 owner CPU, +0x04
  free list {next, prev, item = pool}, +0x1C source endpoint, **+0x20 destination endpoint (routing)**, +0x2C next
  pool, +0x30 max data, +0x34 max header, +0x44 free count, +0x48 buffer count. AP and CP pools share one list.
  Linux's AP pool is at `0x16654`: CAPI2 app -> CP, 32 buffers of 0x800 with a 4-byte header, ending at
  `Allocated[AP]` 0x26ec0; all free in the snapshot. Other properties: `Properties[64]` at 0x16550 (34 = CP RPC
  ready, 1), `Size` at 0x16650.
- Doorbell rule both ways: the writer rings only if the FIFO was empty (reader index == old write index), so a
  reader must drain to empty. Returning a buffer: status 0, then its offset into the owner's free FIFO.
- **RPC** in a buffer: 4-byte header (channel 0, zeros) then XDR (big-endian words): msgType (0 request, 1
  response, 2 ack), client index, tid, client id, msg id, payload present, then the family's pre-header and
  payload. Every request gets an ack (msg id 0x3FFE) then a response (msg id = response id). Startup sends
  nothing; Linux in CWM only sent `MSG_HAL_ADC_CTRL_REQ` 0x4B32 (battery ADC), e.g. tid 0x38:
  `0 2 38 0 4b32 1 4b33 0 0 1 1 1 c006 d005daf0 0 0 0 1`, ack `2 2 38 0 3ffe 1 0 0`, response
  `1 ee 38 0 4b33 1 0 0 0 1 13e 0 ...` (ADC value 0x13E). CP log buffers (endpoint 5) carry readable trace text
  (`[CP][RPC DE] msgid=0x4b32 ...`). Message ids: CAPI2 `taskmsgs.h` (`capi2_gen_mids.h` is stale).

## First request (2026-11-27, `totoro_cp.cpp`, `cp.ping` default 1, `cp.ping_s` 20)

At 20 s: check size, both sides configured, no crash, power-save word 0, endpoints 1/2 owners, property 34, all
FIFOs empty, and find the AP CAPI2 pool by its fields; any failure refuses (`ping -n`) and writes nothing. Then
take a free buffer of that pool in place, write the ADC request (tid 0x100, channel 1), put it in FIFO 0x38 and
ring IRQ 94 if the CP had drained it. Every second after: clear IRQ 95, drain 0x2058 (decode RPC, keep log
text, give each CP buffer back through 0x1048), drain 0x3068. Chord: `CP R: ping ...`, `CP R: rx ...`,
`CP R: rpc ...` (first XDR words), `CP R: cp log: ...`.

**Handset result (2026-11-27, `docs/boot/logs/cp-1127-run2.log`): the CP answers Symbian.** All checks passed;
request at 20.04 s in AP buffer `0x166c0`, doorbell rung; by the next sample (21.04 s) the CP had consumed it,
returned our buffer, and sent an ack `2 2 100 0 3ffe 1 0 0` and the response `1 ee 100 0 4b33 1 0 0 0 1 13e 0`
(result 0, **ADC 318 = 0x13E**, as Linux read). Its log buffer: `[CP][RPC DE] msgid=0x4b32
str=MSG_HAL_ADC_CTRL_REQ tid 6 cid 0`, `[CP][RPC EN] msgid=0x3ffe str=MSG_CAPI2_ACK_RSP`, `HandleSysReqMsg
msg=0x4b32 clientID=0 ret=0`, `[CP][RPC EN] msgid=0x4b33` (its "tid" is its own count, ours was 0x100). 100 s
later: no crash, handshake unchanged, FIFOs AP->CP 1a/1a, CP buf ret 37/37, CP->AP 37/37, AP buf ret 1a/1a
(balanced: one request, three CP buffers back). So adopting the dead kernel's AP half works.

**First CAPI2 request works (2026-11-28, `docs/boot/logs/cp-1128-run3.log`).** 5 s after the ADC response:
`MSG_SYSPARAM_GET_SW_VERSION_REQ` 0x4108 (taskmsgs.h) as 15 XDR words: RPC header `0 1 101 40 4108 1`, CAPI2
header `40 4108 4109 0` (client id, msg, response msg, result), ClientInfo `40 101 80000001 0 101` (client id,
client ref = tid, dialog id 0x80000000|n, SIM 0, reserved = tid), no payload. Client id 64 (`AP_CLIENT_ID_START`,
what KRIL would get) is accepted without any registration. Ack `2 1 101 40 3ffe 1 0 0` and response (76 bytes)
`1 1 101 40 4109 1 | 40 4109 0 0 | 40 101 80000001 0 101 | b "S5360XXLF1\0"` (result 0; the string as a length
word and bytes): **modem software S5360XXLF1**. No crash over 235 s, FIFOs balanced. So CAPI2 framing = RPC
header, 4-word CAPI2 header, 5-word ClientInfo, then the message's XDR body; responses echo the ClientInfo.

**Radio on, first try (2026-11-28, `docs/boot/logs/cp-1128-run4.log`): the CP asks the AP things and asserts
when nobody answers.** `MSG_SYS_GET_SYSTEM_STATE` 0x4044 answered state 0 (off); `MSG_SYS_POWERUP_NORF` 0x4012
got no ack. Instead, 1 s later, the CP sent the AP a *request*: `0 4 1 0 4b02 1 4b03 0 | 0 0 0 12400` =
`MSG_CPPS_CONTROL_REQ` (CP persistent storage) cmd 0 `COPY_NVS_FILE_TO_SM`, address 0, offset 0, size 0x12400
(= the `PersistentData` area at 0x4150). Unanswered, the CP later set `CrashCode` 3 (`CAST`, assert), dump
pointer 0x80c091e4.

What the AP has to serve (SYS RPC requests 0x4B00..0x4B39, `sys_gen_mids.i`; Linux's answers in
`fuse_ril/bcm_cp_cmd_handler.c`):

| Request | Body | Linux answer | Response payload |
|---|---|---|---|
| 0x4B02 CPPS control | cmd, address, offset, size | cmd 0: read `/data/cp_data.txt` into PersistentData + offset; no file -> 4 `FILE_OP_FAIL` ("maybe first boot"); cmd 1: write it back | UInt32 result |
| 0x4B04 pedestal mode | enable | TRUE | Boolean |
| 0x4B06 PMU is SIM ready | simldo | regulator state | Boolean |
| 0x4B08 PMU activate SIM | simldo, volt (0 3.0 V, 1 2.5 V, 2 off, 3 1.8 V) | `sim_vcc` regulator on + voltage | none (8 header words) |

`sim_vcc` is MAX8986 SIMLDO: op mode reg 0x20 (00 on / 01 low power / 10 off per PC2PC1 state; 0x11 = on,
low power in deep sleep; 0xAA off), voltage reg 0xB8 bits 7:6 (00 3.0, 01 2.5, 10 3.1, 11 1.8 V; low bits are
ALDO4). Under CWM: 0x20 = 0x11, 0xB8 = 0xD0, so the SIM is powered at 1.8 V before Symbian starts.

Our server (`ServeCpRequest`, 2026-11-28): every CP request is acked (`2 idx tid cid 3ffe 1 0 0`); 0x4B02 gets 4
(the "first boot" path), 0x4B04 TRUE, 0x4B06 the LDO state, 0x4B08 sets the LDO (`TotoroPmuSimLdo`) and an empty
response; anything else is acked and logged (`CP R: cp req ...`) without a guessed response. The CP log text now
keeps the newest 400 characters, so an assert message survives.

**Radio on, second try (2026-11-28, `docs/boot/logs/cp-1128-run5.log`): the radio comes up and searches.** With
the server: CPPS load (32 s) -> 4; `PMU_ACTIVATE_SIM` simldo 0 volt 3 (1.8 V) -> done; `PMU_IS_SIM_READY` -> 1;
`POWERUP_NORF` answered at 33 s; `SIM_PRESENT` 1; `SIM_PIN_STATUS` 0 (ready, no PIN); `POWERUP` answered at
39 s. Indications: SIM detection (`1 1 1 ...`), 2 x `REG_GSM` and 2 x `REG_GPRS` (last GSM: w16 = 2, searching),
`SMS_READY` 0x430; CP log full of layer-1 cell search traces (CCCH, qsearch). RX level polls answered 0xff/0xff
(nothing measured). Unanswered: a CAPI2 request from the CP at 35 s, **`MSG_SIMLOCK_GET_STATUS_REQ` 0x41DC**
(the AP owns SIM-lock policy; KRIL answers every lock `SIM_SECURITY_OPEN`), and at 75 s a CPPS **save**
(cmd 1, answered 4 = failure; Linux writes the file and answers 0). Between 83 and 93 s: `CrashCode` 3 again,
dump 0x80c091e4. Next build: SIM lock answered (20 words: RPC header `1 idx tid cid 41df 1`, CAPI2 header and
ClientInfo all zero as `CAPI2_SerializeRsp` leaves them, five 0 lock states), CPPS save answered 0, and the
crash summary page 0x80C09000 mapped read-only so an assert prints its words and text.

**Registered on the network (2026-11-28, `docs/boot/logs/cp-1128-run6.log`).** With SIM lock answered and the
CPPS save accepted: no crash in 239 s. `REG_GSM` x5 / `REG_GPRS` x4; last GSM `1 5 7 134 73f3 62f2 20 0 1 2 1 1 1`
from w15: state **5** (registered, roaming per the spec's codes), LAC 0x134, cell 0x73F3, MCC/MNC raw 0x62F2 /
0x20 (nibble-swapped BCD -> 262 / 02, Vodafone DE: tentative, check against the phone's network). RSSI
indications about once a second (124): `1 36 ff`, RXLEV 0x36 = 54 (about -56 dBm), quality 0xFF; the RX level
query agrees. New CP request: `MSG_HAL_EM_BATTMGR_NOTIFICATION_REQ` 0x4B36 with tid 0 (event 6, level 7,
ADC 0x40B, 7 levels): acked only, harmless. CP log: paging channel monitoring (`RFIC_PCH_MON`).

## Into S60: the fake modem's PN_NETWORK replies from the real network (2026-11-28)

`qembian-patches/zz-modem-live-net.patch` (applied last): the core asks the host (`s->live_net`, set by
`totoro_modem.cpp` HostLiveNet <- `TotoroCpNetState`) for the live registration (ISI status, LAC, CI, PLMN BCD =
the CP's raw words), signal (RXLEV -> percent `rxlev*100/63`, -dBm `110-rxlev`) and operator name, uses them in
`0A 00`/`01`/`02` and `0A 0B`, and every 2 s sends `0A 02` / `0A 1E` to channel 7 (the TSY) when they change. The
fake's virtual SIM is on (`[sim] present`, `rat = 1`, the N8's SIM-present indications), else S60 boots "Offline".
`cp.live=0` turns the live values off.

Found on the way (each with a regression test in `tests/test_cp_live_net.py`):
- the hook first sat at the tail of `SybModemHost`, inside `modem-dtmf.patch`'s context: hybrid.py saw dtmf as
  unapplied and the image was silently not rebuilt; it lives in `SyborgModemState` now (and the build script uses
  `pipefail`);
- **CTelServer died ("IsiMessage OFFSET Invalid") on the first registered `0A 02`**: for status 00/01 the 5800's
  nokiatsy reads `NET_REG_INFO_COMMON` (sub-block 00) `sb+4` and `sb+7` = operator name length n, then
  `GetData(sb+8, 2n)` unchecked (0x80998708..24, objdump of nokiatsy 31.0.101). With the 4-byte sub-block, `sb+7`
  was the LAC's low byte (0x34). Sub-block 00 is now `8 + 2n + 4` bytes (rounded to 4) with the name in UCS-2 BE;
  sub-block 09 follows (0x24 bytes; read up to `sb+0x14`). Found with a frozen delivery log (`MD L`: the last 16
  messages to channel 7, copied when c32exe dies, `totoro_evtrace.cpp`);
- bars flickering: a momentary RXLEV 0xFF became 0 %; 0xFF now keeps the last level;
- operator name: `MSG_MS_PLMN_NAME_REQ` 0x4042 {raw mcc, raw mnc, lac, 0} once per registered PLMN; response
  w15 coding, w16 length, name from w17 (here "Vodafone", coding 0, type 4 = the CP's table); numeric fallback.

Handset (cp-1128-run13.log): S60 shows Vodafone and live bars, stays responsive.

## Settings exit fix, RF-on online status, and USSD bridge (2026-11-28)

- **Settings → Connectivity → Mobile network exit freeze**:
  - `SatSystemState.dll+0xaac` (`0x81c0c254`, `tools/totoro/totoro-5800/sat-regstatus.txt`): `CbsServer` queries `SatServer`, which waited in a nested `CActiveSchedulerWait` on ETel `20092` (`NotifyNetworkRegistrationStatusChange`); `COMMONTSY` (`0x821fe19c`) drops unchanged `0A 02` indications (`cmp r1, r0; beq`), so a late-starting `SatServer` hung forever. Returning `RegisteredOnHomeNetwork` (`5`) unblocks `SatServer` without touching `COMMONTSY`.
  - Unanswered Mobile network requests (`qembian-patches/modem-net-settings.patch`): `GSNetworkPlugin` sends `15 0E` (`MTC_RAT_INFO_QUERY` → `15 71 {02, 00}` GSM-only, completing `ECustomGetCurrentSystemNetworkModesIPC` at `nokiatsy 0x809a9398`), `09 21` (SIM SPN → `09 22 {svc, 24}`), and `09 BE` (SIM CustomAPI read → `09 BF {svc, 24, 0..}`, 32 bytes zero-padded for `nokiatsy 0x809a8c1e`). With these answered, Settings → Connectivity → Mobile network exits cleanly on hardware.
- **Dialer "phone is in offline mode"**: `replies-bb5.txt` answered `15 16` (`MTC_RF_STATUS_QUERY_REQ`) with `79 {00, 00}`; `nokiatsy 0x809936c2` maps byte `[10] == 0` to `4` (RF off / offline) and `!= 0` to `3` (RF on / online). `modem-net-settings.patch` now answers `15 16` with `79 {01, 00}` when `sim_present` and `mtc_state == 0x01`.
- **USSD bridge (`PN_SS` ↔ Broadcom CAPI2 SS)**:
  - `syborg_modem_core.c` (`zz-modem-live-net.patch`): `06 04`/`06 14` (`SS_GSM_USSD_SEND_REQ` / `NO_FDN`, `nokiatsy 0x809a5f92`) replies `06 05 {dcs, type, 00}` and calls `s->ussd_send`; `sybmodem_net_fire` polls `s->ussd_take` and sends `06 06` (`SS_GSM_USSD_RECEIVE_IND`, `nokiatsy 0x809a6040`).
  - `totoro_cp.cpp` + `totoro_modem.cpp`: GSM 7-bit unpack/pack (`UssdUnpack7`/`UssdPack7`) bridging to `MSG_SS_SENDUSSDCONNECTREQ_REQ` (`0x3B22`, resp `0x0B01`), `MSG_SS_SENDUSSDDATA_REQ` (`0x3B24`), `MSG_SS_ENDUSSDCONNECTREQ_REQ` (`0x3B28`), and decoding `MSG_USSD_CALLINDEX_IND` (`0x0B03`), `MSG_USSD_DATA_IND/RSP` (`0x0B00`/`0x0B01`), and `MSG_USSD_SESSION_END_IND` (`0x0B02`).
  - Handset: dialing `*123#` on Vodafone TR no longer rejects as offline and completes ("Done").

Next milestones: voice calls, SMS, and packet data over the CP bridge.
