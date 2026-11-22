# Nokia 5800 (RM-356 31.0.101) WLAN kernel interface: WlmServerSrv / WlanPkt.drv <-> wlanldd.ldd (UMAC) <-> wlanpdd.pdd (TI WHA)

> **Provenance (2026-11-21):** read-only disassembly of the 5800's original `core-flat.img` (qembian
> `build/firmware/RM-356/31.0.101/05+C01.01/`) with `tools/xipdis.py` (Thumb for user code, `--arm` for
> LDD/PDD), plus `WlanPkt.drv` extracted from `rofs1.img` (`tools/rofs.py --extract`) and loaded with
> `tools/e32load.py` (link base 0x8000, addresses below are link addresses). No repository or qembian
> file was changed. Names in *italics* are inferred (from the Symbian/Nokia WLAN design these binaries
> follow and from consistency checks shown below); every number and offset is from the disassembly.
> Items marked **uncertain** are not fully traced. No Nokia code is copied, only addresses, constants
> and behaviour.

Module locations (original core, `core-files.txt`):

| module | address | size | notes |
|---|---|---|---|
| `wlanldd.ldd` | 0x802615a0 (code 0x80261618, text 0x257b0) | 153,528 | Nokia **UMAC** + LDD front end. ARM. |
| `wlanpdd.pdd` | 0x801e4e70 (code 0x801e4ee8, text 0x3f1dc) | 261,516 | TI **TNETW** WHA ("GWSI") over SPI (`spi1.dll`), uses `wlanhpa.dll` |
| `pltwlanpdd.pdd` | 0x802252a0 | 246,408 | second TNETW WHA build (*production-line-test variant*); not loaded by WLM |
| `wlanhpa.dll` | 0x80224c80 | 1,436 | GPIO power/IRQ glue for the PDD (`egpio.dll` imports) |
| `wlanhwinit.dll` | 0x80a36300 | 208,000 | TI firmware + init blob, MAC/NVS from modem via ISI |
| `WlmServerSrv.dll` | 0x8231f400 (code 0x8231f478) | 150,756 | WLAN engine; opens the **management** channel |
| `WlanNif.nif` | 0x82347060 | 10,576 | LAN NIF clone; loads `wlanpkt.drv` |
| `WlanPkt.drv` | **ROFS1** `Sys/Bin/WlanPkt.drv` (3,288 B, bytepair-compressed) | | opens the **data** channel |
| `Eapol.dll` | 0x81704b20 | 208,736 | user-space 802.1X / WPA supplicant |

So the kernel drivers **do exist in the original core** (like BC02.LDD); they are only missing from the
totoro hybrid. `WlanPkt.drv` is not in the core at all (ROFS1); check that the hybrid's ROFS carries it.

## Headline findings

* **One LDD, two units.** Factory name `"wlan"` (file `wlanldd.ldd`), `TVersion(1,0,0)`, no PDD name, no
  info buffer. **Unit 1 = management** (opened by WlmServerSrv in the WLAN server process), **unit 0 =
  data / "ethernet"** (opened by `WlanPkt.drv` inside the ESock/NIF process). The LDD itself dispatches
  on the unit stored at channel+0x80.
* The management API is a **message ("OID") interface**: one async request (#3) carries a <=108-byte
  struct whose first word is an OID `0x0C0000nn`; **23 OIDs (0x0C000000..0x0C000016)** are used
  (connect, start IBSS, scan, stop scan, disconnect, power mode, RCPI trigger, TX power, configure,
  get RCPI, disable/enable user data, add cipher key, add/remove multicast, BSS-lost params, rate
  adaptation, rate policies, power-mgmt params, PS traffic override, statistics, U-APSD, TX queue).
* **Events** come back as a **single TUint32 indication code** (request #0 on unit 1), 14 codes (0..13).
* **Frames** go through a per-channel **shared memory block of 0xBAB4 bytes** (`DSharedIoBuffer`,
  mapped into the client process, user address returned by `DoControl(3)`): 0x38-byte header,
  **one TX buffer**, **30 RX buffers**, each buffer 0x604 bytes: `{u32 type; u32 len; u16 ?; u8 data[];
  ... u32 UP @0x5fc; u32 RCPI @0x600}`. Data frames are **Ethernet II (802.3 DA/SA/EtherType)**,
  max 1514 bytes, plus an 802.1D user priority. **Scan results are delivered as raw 802.11
  beacon/probe-response frames** (frame type 2) on the management channel, with an RCPI value.
* **EAPOL 4-way / group handshake is done in user space** (`Eapol.dll`); keys come down via OID
  0x0C00000C (add cipher key); 802.1X port control via OIDs 0x0A/0x0B (disable/enable user data).
* The LDD contains Nokia's **UMAC** (MLME: auth/assoc/scan/power-save state machines,
  "UMAC: WlanDot11Synchronize::..." panic strings) and talks to the PDD through **WHA**
  (`wlanwha.h`: SendPacket/ReceivePacket of raw 802.11 frames, Join, Scan, AddKey, ReadMib, ...).
  A FullMAC BCM4330 cannot sit under WHA, so the stand-in must be a **whole replacement `wlanldd`**
  that implements the user-facing OID/frame API directly (option (a), confirmed).

---

## 1. Who opens the driver, with what

### 1a. Driver loading (WlmServerSrv)

Load path (two copies of the same code, `0x82337232` and `0x82337308`, vtable entries of the driver-
interface class at vtable 0x823416f0):

```
82337256: 68cd      ldr  r5, [r1, #12]          ; wlanhwinit object (+0x30) vfunc +12 =
8233725a: 47a8      blx  r5                     ;   GetHwInitData(&init,&initLen,&fw,&fwLen)
8233725e: a1ad      add  r1, pc, #692           ; -> 0x82337514 L"wlanpdd"
82337264: blx  User::LoadPhysicalDevice
8233726c: 2800      cmp  r0, #0 / 82337270: adds r0,#11 ; 0 or KErrAlreadyExists(-11) ok,
82337274..: error path -> state 6, init fails     ;   ANY other error aborts WLAN start
82337286: a1a7      add  r1, pc, #668           ; -> 0x82337524 L"wlanldd"
82337290: blx  User::LoadLogicalDevice          ; same 0 / -11 rule
823372b0: 2101      movs r1, #1                 ; unit 1
823372b2: 3034      adds r0, #52                ; RWlanLogicalChannel at this+0x34
823372b6: bl   0x8233b46c                       ; Open + InitSystem (below)
823372c8: bl   0x82337d52                       ; start indication AO (req 0)
823372da: bl   0x82337e22                       ; DoControl(3) + start frame-RX AO (req 1)
82337302: bl   0x82337790                       ; first OID: 0x0C000008 Configure (0x2c bytes)
```

Unload (`0x823371a0`, driven by the CenRep `KWlanUnloadDriverTimer` idle timer): synchronous
`DoRequest(5)` (finit), `Close`, `User::FreeLogicalDevice(L"wlan")` (0x823371f4, string 0x823374f4),
`User::FreePhysicalDevice(L"wlan.phys")` (0x82337208, string 0x82337500). So the PDD factory object is
named **"wlan.phys"**, the LDD factory **"wlan"**. WLM loads and unloads the drivers repeatedly
(every WLAN on/off), so the stand-in must survive repeated load/open/close/free cycles.

### 1b. Management channel open: `0x8233b46c` (WlmServerSrv)

```
8233b47c: a114      add  r1, pc, #80            ; -> 0x8233b4d0 L"wlan"
8233b484..8233b48c: TVersion(1, 0, 0)           ; movs r2,#0 / movs r1,#1 / movs r3,#0
8233b496..: [sp]=0 (no PDD name), [sp+4]=0 (no info), [sp+8]=0 (EOwnerProcess)
8233b49e: 0033      movs r3, r6                 ; unit = 1 (caller's r1)
8233b4a6: blx  RBusLogicalChannel::DoCreate
8233b4b0: 2104      movs r1, #4                 ; DoRequest(4, status, a1 = &{init,initLen,fw,fwLen})
8233b4b8: blx  RBusLogicalChannel::DoRequest(int, TRequestStatus&, void*)
8233b4be: blx  User::WaitForRequest             ; synchronous "init system"
```

### 1c. Data channel open: `WlanPkt.drv` (CPcCardControlEngine, link addr 0x825e)

```
8278: a15b      add  r1, pc, #364               ; -> 0x83e8 L"wlan"
8280..8288: TVersion(1, 0, 0)
829c: 2300      movs r3, #0                     ; unit = 0
82a2: blx  RBusLogicalChannel::DoCreate         ; no PDD name, no info
82ac: 3234      adds r2, #52                    ; &this->iBlock (+0x34)
82b0: 2103      movs r1, #3
82b2: blx  RBusLogicalChannel::DoControl(int, void*)   ; DoControl(3, &blockUserAddr)
```

WlanNif.nif itself imports no `RBusLogicalChannel`; it loads `L"wlanpkt.drv"` (string 0x8234903c)
with `RLibrary::Load` (0x823471b0) and talks to `WlmServer.dll` (RWLMServer client, exports
#4/15/18/19/22/23/33/37/38) for IAP/notification purposes only.

### 1d. LDD side dispatch (wlanldd.ldd, HandleMsg at 0x802629fc)

```
80262a24: cmp r6, #0x80000000      ; ECloseMsg
80262a60: cmn r6, #0x80000001      ; KMaxTInt -> DoCancel(m.Int0) = 0x80262934
80262a80: cmp r6, #0 / bge          ; >=0 -> DoControl 0x80262188, <0 -> DoRequest(~id) 0x80262894
80262194: cmp ip(=[ch+0x80]), #1    ; unit 1 -> mgmt DoControl 0x80262100 / DoRequest 0x802626e0
802621a4: cmp ip, #0                ; unit 0 -> data DoControl 0x80262018 / DoRequest 0x80262214
```
A wrong unit/number panics "WLANLDD: panic" (`bl 0x8026315c`). The LDD does **not** import
`Kern::QueryVersionSupported` (the PDD does), so the version is effectively not checked by the LDD.

## 2. Function list per channel

### 2a. Unit 1 (management) — requests (`0x802626e0`, jump table at 0x8026272c)

If the request's second user pointer (a2) is non-NULL the LDD first reads **8 bytes** from it
(`80262704..80262710`: `{TAny* outBuf; TUint outLen}`), used as the command output buffer.

| req | user-side caller | meaning | args / buffers |
|---|---|---|---|
| 0 | `0x82337d46` `DoRequest(0, st, this+0x24)` | *notify / indication* | a1 = user ptr to **one TUint32**; LDD stores st at ch+0x90, a1 at ch+0x9c (`802627f4`), completes when an indication is queued (0x80262354) |
| 1 | `0x82337e16` `DoRequest(1, st)` | *receive frame(s)* (mgmt RX) | completes at once if frames queued (`8026280c`, 0x802634a8), else parks st at ch+0x94 |
| 2 | `0x82337eb4` `DoRequest(2, st, &w)` + WaitForRequest | *send frame* (mgmt TX: EAPOL, test) | frame already written to the TX buffer of the shared block; a1 -> one TUint32 (always 0 from WLM) read at `80262850` |
| 3 | `0x8233b438/0x8233b45a` | *management command (OID)* | a1 -> OID message, LDD copies **0x6c bytes** into ch+0x1bc (`80262788`); a2 -> {outBuf,outLen}; embedded user pointers (connect) are fetched by 0x80262574; KErrNoMemory (-4) if that fails (`802627c0`) |
| 4 | `0x8233b4b8` (sync) | *init system* | a1 -> 16 bytes `{const TUint8* initData; TUint initLen; const TUint8* fwData; TUint fwLen}`; LDD reads it into ch+0x6c and copies both blobs into kernel heap (`802625dc..8026266c`) |
| 5 | `0x823371da` (sync) | *finit system* | no args; calls UMAC vfunc +0x28 (`802625cc`) |

Command (req 3) wrapper `0x8233b3d2`: `new` 0x6c bytes, `memcpy` the message in (0x82337534), then
either `DoRequest(3, localStatus, msg, outDesc); WaitForRequest` (synchronous when no TRequestStatus is
given, used for add-cipher-key) or `DoRequest(3, *aStatus, msg, outDesc)` and **frees the message
immediately** (`8233b462`), i.e. the LDD must copy the message during the call. Only one command is
outstanding at a time (single status slot ch+0x8c).

Unit 1 controls (`0x80262100`): **3** = map shared block, a1 = user `TAny**` (panic if NULL);
**4** = unmap. Nothing else.

Unit 1 cancel (`0x80262934`): mask **1** = cancel indication request (also flushes the indication
queue, `0x802628f4`), mask **2** = cancel frame RX; both complete with **-15** (`mvn r2,#14`,
observed value). User side: `DoCancel(1)` at 0x82337d6a, `DoCancel(2)` at 0x82337f28.

Command completion status mapping in the engine (0x82338cfc): 0 ok; -1 not found; -3 cancel; -4 no
memory; -5 not supported; -6 argument; -11 already exists; -14 in use; -33 timed out; anything else =
general failure.

### 2b. The 23 management OIDs (unit 1, request 3)

Wrappers in WlmServerSrv `0x8233759e..0x82337cb4` (one AO, `this+4` = status); OID base literals
`0x82337950 = 0x0C000001` and `0x82337cc8 = 0x0C000012`. Sizes are the `TPtr8` lengths passed to the
wrapper (= bytes the LDD copies, max 0x6c). *Names* are inferred; the struct layouts are from the code.

| OID | wrapper | size | *name* and layout (offsets from start of message, +0 = OID) |
|---|---|---|---|
| 0x0C000000 | 0x82337c46 | 0x50 | *Connect*: +4 SSID {u32 len; u8[32]} (0x24), +0x28 BSSID[6], +0x30 *auth algorithm*, +0x34 *encryption/cipher*, +0x38 *(bool/enum)*, **+0x3c `const u8*` scan-response frame body, +0x40 u16 its length**, **+0x44 `const u8*` IE data (WPA/RSN IE to put in assoc req), +0x48 u16 length**, +0x4c `const` ptr to 0x34-byte *pairwise key* {cipher, len, key[32], MAC[6], index} or NULL. The LDD reads these three user buffers itself (`802623fc..80262574`, ThreadRawRead of 0x34 / len bytes) |
| 0x0C000001 | 0x8233759e | 0x3c | *StartIBSS*: +4 SSID (0x24), +0x28.. 4 words (*beacon interval, ATIM, channel, encryption*) |
| 0x0C000002 | 0x823375f2 | 0x5c | *Scan*: +4 mode (active/passive), +8 SSID (0x24), +0x2c *scan rate*, +0x30 32-byte *channel set* (per-band bitmaps), +0x50 *min channel time*, +0x54 *max channel time*, +0x58 *split scan* flag. **No output buffer** (results arrive as frames, see 2d) |
| 0x0C000003 | 0x82337656 | 4 | *StopScan* |
| 0x0C000004 | 0x82337694 | 4 | *Disconnect* |
| 0x0C000005 | 0x823376d0 | 0x10 | *SetPowerMode*: +4 mode, +8 *wake-up mode/interval*, +0xc u8 *listen interval* |
| 0x0C000006 | 0x82337716 / 0x82337aa4 | small (helper 0x8233d7ae) | *SetRcpiTriggerLevel*: +4 level |
| 0x0C000007 | 0x82337752 | 8 | *SetTxPowerLevel*: +4 level (dBm) |
| 0x0C000008 | 0x82337790 | 0x2c | *Configure* (sent once after init): +4 u16 *RTS threshold*, +8 *max TX MSDU lifetime*, 6 more words (*voice/QoS/keep-alive/scan timing settings from CenRep*) |
| 0x0C000009 | 0x823377f0 | 4, out 4 | *GetLastRcpi*: output = u32 RCPI |
| 0x0C00000A | 0x82337b7e | 4 | *DisableUserData* (802.1X port closed: only EAPOL passes) |
| 0x0C00000B | 0x82337bba | 4 | *EnableUserData* (port open) |
| 0x0C00000C | 0x82337bf6 | 0x3c, **synchronous** | *AddCipherKey*: +4 cipher/key type, +8 u8 *key index*, +9 key[<=32], +0x2c key length, +0x30 peer MAC[6] (bcast = group key), +0x38 *default/flags* |
| 0x0C00000D | 0x8233783a | 0xc | *AddMulticastAddr*: +4 MAC[6] |
| 0x0C00000E | 0x8233783a | 0x10 | *RemoveMulticastAddr*: +4 *remove-all flag*, +8 MAC[6] |
| 0x0C00000F | 0x823378ae | 0xc | *ConfigureBssLost*: +4 beacon-lost count, +8 u8 failed-TX count |
| 0x0C000010 | 0x823378f0 | 0x10 | *SetTxRateAdaptParams*: +4 8 x u8 thresholds/checkpoints, +0xc probe flag |
| 0x0C000011 | 0x823379b0 | 0x6c | *ConfigureTxRatePolicies*: +4 0x54-byte policy table, +0x58 u32 *rate mask*, +0x5c 16 bytes *initial rate per AC* |
| 0x0C000012 | 0x8233795e | 0x18 | *ConfigurePwrModeMgmtParameters*: u32/u16 timeouts and frame thresholds (light/active/deep) |
| 0x0C000013 | 0x82337ade | 0x24 | *ConfigurePwrModeMgmtTrafficOverride*: 8 words (per-AC x light/deep flags) |
| 0x0C000014 | 0x82337a0e | 4, **out 0xc4** | *GetFrameStatistics*: 196-byte counters output |
| 0x0C000015 | 0x82337a58 | 0x18 | *ConfigureUapsd*: +4 max service period, +8..+0x14 per-AC U-APSD flags |
| 0x0C000016 | 0x82337b38 | 0x10 | *ConfigureTxQueue*: +4 queue id, +8 u16 medium time, +0xc max TX MSDU lifetime |

**uncertain:** the exact meaning of individual fields inside 0x11/0x12/0x13/0x15 and of the three
words after BSSID in Connect; the names come from the call-site shapes in the engine's driver-interface
class (vtable 0x823416f0, entries 4..24 call exactly these wrappers in this order).

### 2c. Indications (unit 1, request 0)

The indication AO is only 0x28 bytes and passes `this+0x24` (`82337d3c..82337d46`), so an indication is
**one TUint32**. Engine translation `0x8233885e` (`__ARM_switch8`, 14 cases + default):

| LDD code | -> engine code | *meaning* |
|---|---|---|
| 0 | 0 | media disconnect (deauth/disassoc by AP) |
| 1 | 13 | OS power standby |
| 2 | 1 | HW failed |
| 3 | 2 | consecutive beacons lost |
| 4 | 4 | consecutive TX failures |
| 5 | 3 | power-mode set failures |
| 6 | 5 | BSS regained |
| 7 | 6 | WEP decrypt failure |
| 8 | 7 | pairwise key MIC failure |
| 9 | 8 | group key MIC failure |
| 10 | 10 | RCPI trigger |
| 11 | 9 | scan completed |
| 12 | 11 | signal-loss prediction |
| 13 | 12 | AP test opportunity / PS test trigger |
| >=14 | 1 | (treated as HW failed) |

The names are inferred, but the permutation (only 1<->13, 2->1, 3->2, 5->3, 10/11 swapped) matches
exactly the reordering between Nokia's UMAC indication enum and the engine's `core_am_indication`
enum, so confidence is high.

### 2d. Shared frame block (both units, `DoControl(3)` / `DoControl(4)`)

LDD: `DSharedIoBuffer::New(size 0xbab4, attr 0xff006)` (literals 0x80263980/0x8026397c; call
0x8026380c), `UserMap(client process)` (0x802632f0), then:

```
80263318: add r0, r5, #0x400 / add r0, r0, #0x23c   ; block+0x63c  RX pool
80263320: add r1, r5, #0x38                          ; block+0x38   TX buffer
80263330: KernelToUser(block+0x38) -> [block+0]      ; 0x80263708: str r1,[r0]
8026334c: KernelToUser(block+0x63c) -> [block+4]     ; 0x80263710: str r1,[r0,#4]
80263368: KernelToUser(block) ; ThreadRawWrite(a1, &u, 4)   ; user gets the block address
80263718..: zero [0],[4], 30 x u8 at block+8.., [0x28]   ; init loop "cmp r1,#0x1e"
```

Layout (*RFrameXferBlock*), 0xBAB4 = 0x63c + 30 x 0x604:

| offset | type | use |
|---|---|---|
| 0x00 | user ptr | -> TX buffer (block+0x38) |
| 0x04 | user ptr | -> RX pool (block+0x63c), 30 buffers of 0x604 |
| 0x08 | u8[30] | RX ready list: buffer indices, read in order |
| 0x28 | u32 | number of RX buffers still to read (user decrements) |
| 0x2c | u32 | read position in the list (user increments) |
| 0x38 | 0x604 | TX buffer |
| 0x63c | 30 x 0x604 | RX buffers |

Buffer (*TDataBuffer*, 0x604 bytes):

| offset | use |
|---|---|
| 0x000 | u32 frame type: **1 = Ethernet II**, **2 = 802.11 frame**, **4 = SNAP** (*), **8 = test frame** (engine maps its 0/1/2/3 -> 1/2/4/8 at 0x82338e28 and back at 0x82338e44) |
| 0x004 | u32 frame length |
| 0x008 | u16 (*not used by user side*, **uncertain**: offset/flags) |
| 0x00a | frame data, max 0x5ea = 1514 bytes (WlanPkt RX check `87a6: cmp r2, #0x5ea`) |
| 0x5fc | u32 802.1D user priority 0..7 (TX: written by sender; RX data: read by WlanPkt) |
| 0x600 | u32 RCPI (RX on mgmt channel, passed to the engine's receive_frame, 0x82337ed2..0x82337ef0) |

RX consumption (WlanPkt CReceiver::RunL 0x878e, engine mgmt RX 0x82337ec4): while `[0x28] != 0`:
`[0x28]--; idx = block[8 + [0x2c]]; [0x2c]++; buf = [4] + idx*0x604` (`8868..8884`,
`82337efc..82337f12`); then re-issue the RX request. So the driver, before completing an RX request,
writes the indices of the filled buffers into block+8.., the count into +0x28 and **0 into +0x2c**
(*inferred*: the user never resets +0x2c). Buffers are presumably owned by user space until the next RX
request is issued (**uncertain**; safest for the stand-in: do not reuse a listed buffer until the next
RX request arrives).

TX (one frame in flight per channel): user writes type/len/data/UP into the buffer at `[block+0]`, then
issues the send request; the next send is only issued after completion (WlanPkt CSender 0x86a8).

### 2e. Unit 0 (data) — requests, controls, cancel

| call | user site (WlanPkt link addr) | LDD | meaning |
|---|---|---|---|
| `DoControl(0, cfg)` | `83a8` (`TBuf8<12>`, MAC = `Ptr()+3`, `83b2: adds r0,r0,#3`) | `8026204c..802620ac` writes **9 bytes**: 3 zero bytes + MAC[6] (MAC from UMAC vfunc +8) | *get config / MAC* |
| `DoControl(3, &blk)` | `82b2` | `802620c0` | map shared block |
| `DoControl(4)` | `837c` | `80262040` | unmap |
| `DoRequest(0, st)` | `8782` (CReceiver) | `80262240`: completes immediately if frames pending else parks at ch+0xac | receive |
| `DoRequest(1, st)` | `8552` (CSender) | `8026222c`: status at ch+0xa8, hands TX buffer to UMAC (0x802621d0) | send |
| `DoCancel(2)` | `88a4` | `802629c8` -> completes RX (ch+0xac) with -15 | cancel receive |
| `DoCancel(4)` | `849e`, `8358` | `802629a8` -> completes TX (ch+0xa8) with -15 | cancel send |

## 3. Where the data path meets TCP/IP

`WlanNif.nif` is the standard Symbian LAN NIF (`CLANLinkCommon`, `CLanIp4Bearer`, `CLanIp6Bearer`,
packet-driver factory loaded by name `wlanpkt.drv`, bearers "EthWlan4"/"EthWlan6"). `WlanPkt.drv`
(classes `CPcCardPktDrv`, `CPcCardControlEngine`, `CSender`, `CReceiver`) is the only user of unit 0.

* **TX** (`84ac`): the RMBufChain from the NIF has a **1-byte first MBuf holding the 802.1D priority**;
  WlanPkt skips it, copies the rest (an **Ethernet II frame: DA, SA, EtherType, payload**, no 802.11
  header, no SNAP) to `buf+0xa` (`84f8..84fa`), sets `type = 1` (`84ec`), `len`, and `UP` at
  `+0x5fc` (`8510: str r2,[r0,#0x3c]` with r0 = buf+0x5c0). Four software queues by UP
  (`8566`: UP 6/7 -> VO, 4/5 -> VI, 0/3 -> BE, 1/2 -> BK), 10 frames each.
* **RX** (`878e`): for each ready buffer, length 1..1514 is wrapped in an RMBufChain, a 1-byte MBuf with
  `UP` from `+0x5fc` is prepended (`8802..884a`), and the chain goes to the NIF (vtable +0x40).
* MAC address for the interface: data `DoControl(0)` bytes 3..8.
* So the stand-in's data path is a plain **Ethernet frame pipe**: BCM4330 (FullMAC, BDC/SDPCM) already
  delivers and accepts 802.3 frames; only the UP field (from 802.1D/BDC priority) needs filling.

## 4. wlanhwinit.dll

* Exports 14 (CWlanHwInit, `MWlanHwInitInterface`, see `platform/wlanhwinit*.h`). Vtable +12 =
  `GetHwInitData(&init, &initLen, &fw, &fwLen)` (called at 0x82337256), +16 = `GetMacAddress`
  (0x823374d8). Imports `iscapi.dll` / `isimessage.dll`: the **MAC address and per-unit NVS/calibration
  come from the cellular modem's permanent storage over ISI** (class `CWlanHwInitPermParser`).
* The ~200 KB body is the chip firmware: string `"Rev 4.0.4.12.9"` plus TI-looking data;
  together with `wlanpdd.pdd` strings (`TNETW_Driver_Create`, `TnetwDrv`, `GWSI_*`, `spia`) the 5800's
  chip is a **Texas Instruments TNETW-family (WL1251-class) on SPI**.
* Hand-off to the kernel: unit 1 **`DoRequest(4)`** with `{init, initLen, fw, fwLen}` (16 bytes); the
  LDD copies both blobs (`802625dc..8026266c`). The stand-in can complete req 4 with KErrNone without
  reading the pointers (it needs its own BCM4330 firmware + nvram, loaded from its own files).
* Note for the hybrid: if the ISI/PERM path fails, `GetMacAddress`/init data may be empty; the engine
  still calls req 4, and the MAC the engine and NIF see comes from the **driver** (data DoControl(0)),
  so the stand-in should report the BCM4330's own MAC (**uncertain** whether the engine also uses the
  hwinit MAC elsewhere; 0x823374d0 reads it for the engine's get_mac_address).

## 5. LDD <-> PDD split and the stand-in point

* `wlanldd.ldd` (153 KB) = LDD front end + **Nokia UMAC**: 802.11 MLME state machines
  (`"UMAC: WlanDot11Synchronize::OnTxCompleteEvent(): panic"`, `"Umac::HandleAddCipherKey()"`),
  builds auth/assoc/probe frames itself, does 802.1X port control (EtherType checks 0x888E and 0x8013 at
  0x8026e09c..0x8026e1d4 combined with the FC "protected" bit `tst r1,#0x40`), DMA buffers via
  `Epoc::AllocPhysicalRam` + `DPlatChunkHw`.
* `wlanpdd.pdd` (261 KB) = TI's WHA implementation ("GWSI") + TNETW driver, SPI via `spi1.dll`,
  power/IRQ via `wlanhpa.dll`. The interface between them is **WHA** (`epoc32/include/platform/wlanwha.h`:
  `Initialize, Configure, Scan, StopScan, Join, Reset, SetPsMode, SetBssParameters, Measure, ReadMib,
  WriteMib, AddKey, RemoveKey, ConfigureQueue, ConfigureAC, SendPacket, ReceivePacket, Plt`).
* WHA is a SoftMAC/split-MAC contract: the UMAC sends raw 802.11 management frames (authentication,
  association request, probe request templates) through `SendPacket` and expects `Join` to only tune and
  sync to a BSS. The BCM4330 firmware owns MLME (`WLC_SET_SSID`/`join` iovars) and does not let the host
  inject association frames, so a WHA PDD on top of it would have to fake the UMAC's frame exchange:
  impractical. **Option (a) is confirmed**: replace `wlanldd.ldd` with a driver that implements the
  user-facing API in section 2 directly, and drop the Nokia UMAC/WHA layering.
* Size of the user-facing API: **unit 1: 6 requests + 2 controls + 2 cancel bits; unit 0: 2 requests +
  3 controls + 2 cancel bits; 23 OID message types (max 0x6c bytes, ~10 of them can be accepted and
  ignored), 14 indication codes, 4 frame types, one 0xBAB4 shared block layout.** That is far smaller than
  WHA + UMAC (UMAC alone is ~150 KB).
* Constraint: WlmServerSrv refuses to start unless `User::LoadPhysicalDevice(L"wlanpdd")` succeeds or
  returns KErrAlreadyExists, so a `wlanpdd.pdd` must exist. It may be a trivial PDD named `"wlan.phys"`
  (or carry the BCM4330 SDIO/SDPCM transport, which keeps the LDD chip-agnostic). The stand-in LDD must
  not set `KDeviceAllowPhysicalDevice` unless it really wants the PDD bound to the channel
  (DoCreate passes no PDD name).

## 6. EAPOL / WPA

* `Eapol.dll` contains the full supplicant: `eapol_key_state_c`, `"Pairwise key expansion"`,
  `"PMK Name"`, `crypto_aes_wrap_c`, `crypto_sha1_c`, `crypto_sha_256_c`, `crypto_tls_md5_prf_c`,
  `"Unknown EAPOL-Key Handshake state"`, PMKSA caching, CCKM. So the **4-way and group-key handshakes run
  in user space**; EAPOL frames travel on **unit 1** (mgmt TX req 2 with type 1, mgmt RX req 1), and
  keys come down through **OID 0x0C00000C AddCipherKey** (synchronous), with **0x0A/0x0B** to close/open
  the port. WPA/RSN IEs for the association request come in **Connect +0x44/+0x48**.
* Stand-in implications for BCM4330: disable the firmware supplicant (`sup_wpa 0`), set `wsec` and
  `wpa_auth` from the Connect cipher/auth fields and the RSN/WPA IE (or `wpaie`/`vndr_ie`), pass EAPOL
  (EtherType 0x888E) frames up on unit 1 instead of unit 0, plumb keys with `WLC_SET_KEY`
  (pairwise vs group from the MAC/index in the OID), and map `WLC_E_MIC_ERROR` to indications 8/9.
  Frame routing of 0x888E/0x8013 to unit 1 is *inferred* from the EtherType checks in the UMAC and from the
  engine's frame API; data frames go to unit 0.

## 7. HW-specific configuration that could reject a non-Nokia chip

* No chip-ID query in the user-facing API: the engine never reads a chip version/capability from the
  driver; all tuning comes from CenRep `KCRUidWlanDeviceSettingsRegistryId 0x101F8E44`
  (`platform/wlandevicesettingsinternalcrkeys.h`: scan times, RCPI thresholds, power-save timers,
  `KWlanUnloadDriverTimer`, ...) and is pushed down via OIDs 0x05..0x08, 0x0F..0x16. Unknown
  parameters can be accepted and ignored.
* Things that **can** stop WLAN: (1) `LoadPhysicalDevice(L"wlanpdd")` / `LoadLogicalDevice(L"wlanldd")`
  failing (section 1a); (2) req 4 (init) or the first `Configure` OID completing with an error;
  (3) `wlanhwinit.dll` failing in its constructor (ISI to the modem; **uncertain** how it behaves when the
  modem is absent, since `GetHwInitData` is a void call); (4) feature flags for WLAN (FeatureManager)
  and the `KWlanOnOff`/`KWlanForceDisable` keys, outside the driver.
* Scan results must look like real 802.11 management frames (beacon / probe response with full header
  and IEs, frame type 2, RCPI at +0x600): the engine parses them itself (it even hands the stored
  frame body back to the driver in Connect +0x3c). A BCM4330 stand-in therefore has to **synthesize
  beacon frames from `wl_bss_info_t`** (BSSID, capability, beacon interval, the IE blob it already
  returns) and finish a scan with indication 11 plus completion of the Scan OID request.
  RCPI scale: *802.11k RCPI = 2 x (dBm + 110)* (**uncertain** that the engine expects this exact scale).

## Recommended stand-in (summary)

* `wlanldd.ldd` (factory `"wlan"`), units 0 and 1, one shared `0xBAB4` block per open channel mapped into
  the opening process; implements the tables in 2a/2b/2c/2d/2e. Kernel threads/DFC queue of its own.
* `wlanpdd.pdd` (factory `"wlan.phys"`): BCM4330 SDIO1 + SDPCM/BDC transport and firmware/nvram load
  (power GPIO 24, host-wake GPIO 18, see `docs/drivers/audio-wifi-modem.md`), or a dummy if the transport
  lives in the LDD.
* Must implement for real: Connect, Disconnect, Scan/StopScan (+ beacon synthesis), AddCipherKey,
  Disable/EnableUserData, Add/RemoveMulticast, GetLastRcpi, GetFrameStatistics (zeros ok), SetPowerMode
  (map to PM0/PM2), indications 0/3/6/8/9/10/11, data TX/RX, EAPOL routing, init/finit.
  Accept-and-ignore: StartIBSS (return KErrNotSupported), RcpiTrigger (or implement with RSSI polling),
  TxPower, Configure, BssLost, RateAdapt, RatePolicies, PwrMgmt params, TrafficOverride, U-APSD, TxQueue.

## 8. Verified on the handset (2026-11-22): what the stand-in needed beyond the above

WPA2-PSK works end to end on the GT-S5360 (scan, connect, 4-way handshake, DHCP, browser). These
points were found on the way; several correct the inferences above.

* **WLAN is a runtime feature from the modem.** `FeatureInfoAdaptation.dll` (0x80978210) maps the
  variant features from `SAFeatureInfoService.dll` to S60 ids by index (switch at 0x80978412): **index 0 =
  `KFeatureIdProtocolWlan` (109)**, 1 = 1538, 2 = 1666, 3 = 1583, 4 = 81, 5 = 82. The 5800 reads them with
  `PN_PHONE_INFO 0x29` {sub-block 0x74: 4 PP ids `0108`, `0023`, `0135`, `0121`}; the parser (0x8097914c)
  maps PP `0108` != 0 to index 0. An all-zero reply switches WLAN off even though `StaticFeatures.dll`
  lists 109. Sub-block layout after `[10]` 00 `[11]` nsb: `74 00 len16 | count32 | count x (id16 value16)`.
* **The engine starts at boot** (ConnMon loads `WlanMgmtImpl.dll`, which starts `WlmServerExe`), and its
  start-up blocks ConnMon and every ConnMon client until it signals `WLMServerSemaphore`.
* **wlanhwinit's modem reads are synchronous, no timer** (0x80a364cc: Send, Receive, WaitForRequest):
  `1B 23 {00}` -> `24 {[10] 00, MAC [11..16]}` (0x80a36686) and `23 04 {record 0x139, 0, 0, length 173}`
  -> `05 {[10] 00, [11] 01, [12] 00, .., [20] u32 length, data from [24]}` (0x80a36546, the TI NVS).
  Unanswered, the engine never starts (and the phone hangs behind ConnMon). **The MAC is stored reversed:**
  `dst[5 - i] = reply[11 + i]` (0x80a36754); the engine hands that MAC to `Eapol.dll`, which drops every
  EAPOL frame not addressed to it, so it must equal the chip's MAC.
* **The shared block must be mapped into the client's process** (`iClient->iOwningProcess`): DoControl
  runs in the driver's DFC thread, where `Kern::CurrentProcess()` is the kernel (the engine faulted on
  `[block+0x28]`, KERN-EXEC 3).
* **Unload/reload:** the engine frees and reloads both drivers on every WLAN use (`KWlanUnloadDriverTimer`);
  anything the LDD creates by name (its DFC queue thread) must outlive the LDD, or the second
  `LoadLogicalDevice` fails and the engine reports "network not found".
* **Scan results vs. the Scan OID:** the engine's frame-RX AO has a higher priority than its command AO
  and registers the scan-frame handler only after the Scan OID completes, so results are held until the
  scan is done (or 30 buffers are full).
* **Before Connect** the engine runs directed scans for the SSID (it needs a result each time), then for
  WPA/WPA2 calls `Eapol.dll` (PMK from the passphrase), then sends ConfigureTxRatePolicies (0x11) and
  Connect (0x00). Open networks skip Eapol.
* **AddCipherKey layout confirmed** (logged without the key): +4 cipher (1 = CCMP), +8 index (0 pairwise,
  2 group here), key at +9 (16 bytes for CCMP; the rest of the 32-byte field is uninitialised), +0x2c
  length, +0x30 peer MAC (ff.. for the group key), +0x38 default. Maps to `wl_wsec_key_t` via "wsec_key".
* **Data `DoControl(0)` takes a raw pointer**, not a descriptor: WlanPkt (0x838c) passes
  `TBuf8<12>::Ptr()` and reads the MAC at +3. A descriptor write fails and the NIF sends DHCP from
  `00:00:00:00:00:00`.
