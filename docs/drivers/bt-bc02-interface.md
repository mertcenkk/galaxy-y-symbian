# Nokia 5800 (RM-356 31.0.101) BT HCI transport: Hci.dll <-> BC02.LDD <-> bc02_uart1.PDD

> **Provenance (2026-11-21):** read-only disassembly of the 5800's original `core-flat.img` (qembian
> `build/firmware/RM-356/31.0.101/05+C01.01/`) with `tools/xipdis.py`. Spot-checked: the UTF-16 names
> `BC02` / `BC02_UART1` in Hci.dll. Everything else is from the disassembly as quoted; items marked
> *uncertain* are not traced. No Nokia code is copied here, only addresses, constants and behaviour.

Source: `core-flat.img` (ROM base 0x80000000), disassembled with `tools/xipdis.py`
(`--arm` for LDD/PDD, Thumb for Hci.dll, `--sdk-lib build/epocroot/epoc32/release/armv5/lib` for names).
Disassembly dumps (`ldd.dis`, `pdd.dis`, `hci.dis`) are regenerated with the command above, not kept.

Module code ranges: BC02.LDD code 0x8017e1b8 (text 0x2974); bc02_uart1.PDD code 0x8017b598 (text 0x2b98);
Hci.dll code 0x804e13e8 (text 0x10110, of which ~0x804e7700-0x804f0500 is **data**: embedded init scripts / patch RAM).

## Headline findings

* The channel is a **Nokia-modified clone of the Symbian serial-comm LDD (DComm / RBusDevComm)**:
  same request numbers (Read=0, Write=1, Break-slot=2, NotifySignalChange=3), same control
  numbers 0-8 (Config, SetConfig, Caps, Signals, SetSignals, QueryReceiveBuffer, ResetBuffers,
  ReceiveBufferLength, SetReceiveBufferLength), config block is a 52-byte `TCommConfigV01`,
  plus Nokia extras 9-12 (power off, sleep enable/disable, ...).
* The wire protocol is **Nokia H4+** (the protocol of Linux `hci_nokia.c` / old `hci_h4p`), *not* plain H4,
  BCSP, H5 or TI HCILL:
  * packet types 0x01/0x02/0x03/0x04 as H4, plus **0x06 = negotiation** and **0x07 = alive** packets;
  * **every packet is padded to an even length** (a 0x00 byte is appended if odd) in both directions;
  * the host first sends a negotiation packet (baud divisor from a 38.4 MHz sysclk, proto 'L'/'D'),
    the chip answers with a 12-byte NEG_ACK containing `man_id`/`ver_id`; `man_id` 0x04 = BCM2048.
* Buffer format on the channel: **the H4 packet-type byte is included** in both read and write buffers.
  One Read returns one whole packet (LDD parses packet lengths, padding included).
* The LDD does packet-boundary parsing and TX even-padding; the PDD *also* contains an H4+ packet-length
  state machine (for RX DMA). Neither the LDD nor the PDD sends any HCI commands; **all chip init
  (negotiation, patch RAM, BD_ADDR, vendor scripts, baud change to 4 Mbit/s) is done by Hci.dll**.
* Hci.dll carries embedded init data for **Broadcom BCM2048 A1 and B0** (patch RAM via 0xFC4C/0xFC4E, strings
  "BCM2048A1/B0 Initialization Configuration") and **CSR BlueCore** (BCCMD over 0xFC00, PS-key writes,
  warm reset), selected by the `man_id`/`ver_id` in the H4+ negotiation reply. Hci.dll opens no files and
  has no ini keys of its own (no RFs/RFile imports); the BD_ADDR comes from the cellular modem over ISA.

---

## 1. How Hci.dll opens the driver

`0x804e4aa4` (factory/ConstructL of the HCTL power object):

```
804e4aa6: a1ef  add r1, pc, #956   ; -> 0x804e4e64  L"BC02_UART1"
804e4aac: blx   TPtrC16::TPtrC16(const TUint16*)
804e4ab0: blx   User::LoadPhysicalDevice(const TDesC16&)   ; KErrAlreadyExists (-11) tolerated
804e4ac2: a1ee  add r1, pc, #952   ; -> 0x804e4e7c  L"BC02"
804e4aca: blx   User::LoadLogicalDevice(const TDesC16&)    ; KErrAlreadyExists tolerated
```

So the files are loaded by name `BC02_UART1` (PDD, file `bc02_uart1.PDD`) and `BC02` (LDD, file `BC02.LDD`).

Channel open, `RBtChannel::Open(TInt aUnit)` at `0x804e712c`:

```
804e7134: 4b0b  ldr r3, [pc,#44]   ; 0x021d (=541)
804e7136: 4d0a  ldr r5, [pc,#40]   ; 0x804e7710 = TLitC16 "BC02"
804e7138: 2101  movs r1, #1
804e713c: blx   TVersion::TVersion(1, 0, 541)
804e7146-714c:  [sp]=0 (aDriver = NULL), [sp+4]=0 (anInfo = NULL), [sp+8]=0 (EOwnerProcess)
804e7150: 0023  movs r3, r4        ; aUnit
804e7156: blx   RBusLogicalChannel::DoCreate(const TDesC&, const TVersion&, TInt, const TDesC*, const TDesC8*, TInt)
```

* LDD name "BC02", version **1.0.541**, **no PDD name** (kernel matches the PDD by the LDD name: PDD is
  registered as "BC02.Rap", i.e. `BC02.<anything>`), **no info buffer**.
* `aUnit` is a flag word, built in `0x804e4b58`:

```
804e4b6a: 68c0  ldr r0, [r0,#12]   ; config word from HCTL config object
804e4b6c: 2104  movs r1, #4
804e4b6e: 4301  orrs r1, r0        ; unit = cfg | 4  when opening "powered"
804e4b72: bl    0x804e712c         ; Open(unit)
...
804e4bc8: 68c1  ldr r1, [r0,#12]   ; unit = cfg (bit 2 clear) when opening unpowered
```

  The LDD interprets only bits 2 and 3 of the unit (`0x8017f7fc and r5,r5,#12`):
  bit 2 (0x4) = power the chip up at create (calls PDD vtbl+0x34); bit 3 (0x8) = enable LDD idle-sleep
  management (`iSleepEnabled` at LDD+0x90). The actual cfg value comes from an object Hci.dll gets from
  bt.prt/its factory - **value not determined** (uncertain).
* LDD factory (`DLogicalDeviceBC02`, ctor `0x8017e4dc`): `iVersion = TVersion(1,1,541)`, `iParseMask = 7`
  (KDeviceAllowUnit|KDeviceAllowPhysicalDevice|KDeviceAllowInfo), `iUnitsMask = 0xffffffff`.
  `Install()` (`0x8017e5d0`) creates its own DFC queue "bt_driver" at priority 27 and names itself "BC02".
* PDD factory (`DPhysicalDeviceBt`, `0x8017ca1c` = Create) accepts TVersion (1,1,122) via
  `Kern::QueryVersionSupported`; object size 0x2f0.

## 2. Requests used by Hci.dll on the channel

All calls go through `RBusLogicalChannel` imports. Complete list (every call site found):

| Kind | No. | Hci.dll site | Args | Meaning |
|---|---|---|---|---|
| DoRequest | **0** | 0x804e3b5a / 0x804e3b70 | a1 = `TDes8*` rx buffer, a2 = NULL or `TInt*` | **Read one HCI packet** (async, CHCTLUartReceiver, buffer 0x800 bytes, HBufC8 at +0x30) |
| DoRequest | **1** | 0x804e3ac2 | a1 = `const TDesC8*` packet, a2 = `TInt*` length (= desc length) | **Write one HCI packet** (async, CHCTLUartSender) |
| DoRequest | **2** | 0x804e4c06 | a1 = NULL, a2 = (TAny*)2 | synchronous query (User::WaitForRequest right after); see section 3 - looks like a diagnostic/self-test status (uncertain) |
| DoCancel | mask **1** | 0x804e42a6 | | cancel Read |
| DoCancel | mask **2** | 0x804e423c | | cancel Write |
| DoControl | **0** | 0x804e3e12 | a1 = `TDes8*` (TBuf8<52>) | get `TCommConfigV01` |
| DoControl | **1** | 0x804e7182 | a1 = `const TDesC8*` (TBuf8<52>) | set `TCommConfigV01` (baud change) |
| DoControl | **3** | 0x804e716c | - | get signals; Hci polls **bit 0 = KSignalCTS** (1 s timeout, 0x804e3d44 / 0x804e3e7a) |
| DoControl | **4** | 0x804e3dc2 / 0x804e3dd4 / 0x804e3f42 | (a1=set, a2=clear) | `SetSignals(0x10,0)` = assert **RTS**, `SetSignals(0,0x10)` = drop RTS |
| DoControl | **6** | 0x804e401a | - | ResetBuffers (after negotiation baud switch) |
| DoControl | **9** | 0x804e7176 | - | **power off / shutdown** (also used after a failed open/config) |
| DoControl | **11** | 0x804e4d14 | a1 = (TAny*)timeout_ms | enable LDD idle-sleep, inactivity timeout 100 or 500 ms (`[this+0x78]`, set at 0x804e4e28 = 100, 0x804e4e9e = 0x1f4) |
| DoControl | **12** | 0x804e4d04 | - | disable LDD idle-sleep |

Not used by Hci.dll: request 3 (NotifySignalChange), controls 2, 5, 7, 8, 10.

### Write format (DoRequest 1)

The descriptor passed is the full packet **including the H4 type byte**. Before writing, Hci calls its own
vtbl+0x2c = `0x804e4104`:

```
804e4104: 2001  movs r0, #1
804e4106: 7011  strb r1, [r2, #0]   ; ptr[0] = packet type (1=cmd 0x804e3ae0, 2=ACL 0x804e3cc0, 3=SCO 0x804e3ce2)
```

Write site:

```
804e3aac: 682a  ldr r2, [r5,#0]     ; desc length word
804e3ab0..b4:   r2 &= 0x0fffffff -> [sp+4] = length
804e3ab8: aa01  add r2, sp, #4 ; [sp] = &length  (a2)
804e3abe: 002b  movs r3, r5         ; a1 = descriptor
804e3ac0: 2101  movs r1, #1
804e3ac2: blx   RBusLogicalChannel::DoRequest(1, iStatus, a1, a2)
```

H4+ negotiation / alive packets are written the same way (type byte 6/7 in the buffer, see section 5).
**Padding to even length is done by the LDD, not by Hci.dll** (section 3).

### Read format (DoRequest 0)

One completed read = one packet, `[type][header][payload][pad?]`. Hci parses it at `0x804e42ac`:

```
804e42c6: 7800  ldrb r0, [r0,#0]   ; type
804e42ce: cmp #2 -> ACL: handle/flags = b1|(b2&0xf)<<8, PB/BC = b2&0xf0, len = b3|b4<<8, payload = buf+5
804e42d4: cmp #4 -> event: code = b1, len = b2, payload = buf+3
804e42d8: cmp #6 -> H4+ negotiation: dlen = b1, handler(buf+2, dlen)   (vtbl+0xc -> 0x804e3f54)
804e42dc: cmp #7 -> H4+ alive: handler(buf+1)                          (vtbl+0x10 -> 0x804e40d6)
```

Lengths are taken from the headers, so a trailing pad byte is ignored. Hci.dll also has a two-phase read
mode (`0x804e4384`: header sizes ACL 4, event 2, neg 1, alive 3, passed via a2) but BC02.LDD ignores a2
for reads (section 3), so effectively one packet per read. SCO (type 3) is not handled on RX.

### Baud/config handling (`0x804e3dda`, SetBaud(rateIdx, mode))

```
804e3de0-3df4:  TBuf8<0x34> cfg ; DoControl(0, &cfg)                ; get TCommConfigV01
804e3e1c..:     iRate = rateIdx (see below)
804e3e34/3e38:  mode 0 -> iSpecialRate = [hctl+0x10]; mode 1 -> [hctl+0x18]
804e3e28/3e84:  mode 3 -> iSpecialRate = 0x3d0900 (4,000,000) and cancel receiver
804e3e8c: iDataBits = 3 (EData8)   804e3e92/94: iStopBits = 0 (1), iParity = 0 (none)
804e3e9c: iHandshake = 0x1204 (ObeyCTS|FreeDTR|ObeyRTS)   if [hctl+0x20]==1 ('L' protocol)
804e3f28: iHandshake = 0x304  (ObeyCTS|FreeRTS|FreeDTR)   otherwise
804e3ea4: DoControl(1, &cfg)
```

Rate index mapping (switch at 0x804e3fbc / 0x804e4b82): config value 17..23 -> `EBps57600..EBps4000000`
(TBps 17..23), next -> `EBpsAutobaud` (0x40000000, rejected by the LDD with KErrNotSupported),
last -> `EBpsSpecial` (0x80000000, rate in iSpecialRate). Exact 17-25 index table is a RVCT switch8 table;
treat the exact edge mapping as **slightly uncertain**.

After a successful SetConfig Hci asserts RTS (`DoControl(4,0x10,0)` at 0x804e3dc2) and waits up to 1 s for
CTS (`DoControl(3)` bit 0) before talking to the chip.

## 3. BC02.LDD (DLogicalChannelBt)

### Create (`DoCreate` = vtbl+0x1c = `0x8017f694`)

```
8017f6a0: mov r0, #1 ; add r1, pc,#700 ("BT Driver Permission Denied")
8017f6ac: bl Kern::DoCurrentThreadHasCapability(ECapabilityCommDD=1, ...)  ; else KErrPermissionDenied (-46)
8017f6bc..6cc: TVersion(1,1,541) ; Kern::QueryVersionSupported            ; else KErrNotSupported
8017f6e4..700: SetDfcQ(factory "bt_driver" queue, or DfcQue0)
8017f724..748: new DBtPowerHandler(0x8c bytes) ; DPowerHandler::Add()
8017f74c: TX ring 1024 bytes  (LDD+0x19c, size +0x1a8, low-water +0x1ac = 512)
8017f770: RX ring 16384 bytes + 16384 flag bytes (LDD+0x1f0 / +0x1f4), thresholds 1/4, 3/4, 1/2
8017f78c: 8192-byte scratch (+0x1f8), 512-byte scratch (+0x1fc)
8017f7f0: PDD->vtbl+0x54(16384)       ; set RX buffer size / start RX DMA
8017f800: PDD+0x08 = this (iLdd)
8017f808: iSleepEnabled(+0x90) = unit & 8
8017f81c: PDD->SetSignals(0, KSignalRTS)   ; vtbl+0x18 - RTS dropped at open
8017f830: PDD->vtbl+0x58()
8017f838: if (unit & 4) PDD->vtbl+0x34()   ; power up at open
```

Capability: **CommDD**. Accepted version: **1.1.541** (Hci asks 1.0.541).

### Message dispatch (`HandleMsg` = vtbl+0x20 = `0x8017f84c`)

```
8017f85c: cmp r1, #0x80000000       ; ECloseMsg -> DoCancel(1),(2),(4),(8)
8017f8bc: cmn r1, #0x80000001       ; ECancelMsg -> DoCancel(mask) (vtbl+0x40)
8017f8e4: cmp r1, #0 ; blt          ; request: DoRequest(~id, status, a1, a2) (vtbl+0x48 = 0x80180574)
8017f93c:                           ; control: DoControl(id, a1, a2) (vtbl+0x44 = 0x8018009c)
```

### DoRequest (`0x80180574`)

```
80180584: bics r0, failSignals(+0x128), signals(+0x124) -> KErrCommsLineFail (-29) if a "Fail*" handshake line is down
801805e4: req 0  Read:  iRxDes=a1 (+0x188), iRxStatus (+0x1d8); 0x80180478 -> ThreadGetDesMaxLength(a1); a2 ignored
801805fc: req 1  Write: if power state(+0x94)==2 -> KErrNotReady(-18); if write pending -> KErrGeneral... ;
                         a1==NULL -> complete KErrArgument; ThreadRawRead(a2, 4 bytes) = length;
                         iTxDes=a1 (+0x1b0), iTxStatus (+0x1d4); 0x80180370 -> copy into TX ring
80180664: req 2  if a1==0 && a2==2: complete immediately with KErrNone if LDD+0x9c==4 else KErrGeneral(-2)
                         (LDD+0x9c is written by the PDD via 0x8017dec8 - a "line toggled" state 1/2/4; looks like a
                          production self-test; uncertain)
801805c0: req 3  NotifySignalChange(a1 = TUint* result, *a2 = mask)  (DComm semantics)
```

### Read path (packet framing)

* PDD->LDD byte callback `RxChar(ch, err, endOfPacket)` = LDD vtbl+0x2c = `0x8017f4a0` stores the byte in the
  RX ring and, if `endOfPacket`, increments the complete-packet counter (+0x1e8); RX ring >3/4 full ->
  `PDD->vtbl+0x40(0)` (flow off), drained -> `vtbl+0x40(1)`.
* PDD->LDD DMA callback `RxBlock(const TDesC8&)` = vtbl+0x24 = `0x8017f08c` copies a block and counts complete
  packets with `0x8017eef0`.
* Packet length parser (both `0x8017eef0` and `0x8017e90c`):

```
8017e930: cmp ip, #2 -> len = 5 + (b3 | b4<<8)      ; ACL
8017e938: cmp ip, #4 -> len = 3 + b2                ; event
8017e940: cmp ip, #6 -> len = 2 + b1                ; H4+ negotiation
8017e948: cmp ip, #7 -> len = 4                     ; H4+ alive
8017e9d0: tst r0, #1 ; bne -> len += 1              ; ROUND UP TO EVEN (H4+ padding)
          (0x8017f080: tst r8,#1 ; addne r8,r8,#1  same in the block counter)
```

  Unknown type bytes are skipped one at a time if PDD vtbl+0x50 (DMA mode) is true (0x8017ea48 loop).
* Read completion `0x8017e9dc`: copies **exactly one packet (incl. pad byte)** to the client with
  `Kern::ThreadDesWrite`, completes the read with KErrNone.

### Write path

`0x80180370` -> `0x8017fb18`: copies the client descriptor into the 1 KB TX ring, then:

```
8017fc38: tst r5, #1                ; odd length?
8017fc44..4c: strb r2(=0), [ring, wr]  ; append one 0x00 pad byte
8017fca0: PDD->vtbl+0x10()          ; EnableTransmit
```

(same at 0x8017e888 for the continuation path). PDD pulls TX bytes with LDD vtbl+0x30 `TxChar()`
(0x8017f59c, returns -1 when empty) or a block with vtbl+0x28 `TxBlock(TDes8&)` (0x8017f370). Write
completes when the ring drains below the low-water mark (KConfigWriteBufferedComplete-style, 0x8017e8cc).

### DoControl (`0x8018009c`) - full switch (`addls pc, pc, r7, lsl #2` at 0x801800f8, 15 entries)

Before every control except 9, if power state (+0x94) != 1 the LDD wakes the chip (own vtbl+0x34 ->
0x8017f644 -> PDD vtbl+0x08). Each control/request also marks the power handler busy (0x8017e440) and
idle afterwards (+0x10 at 0x80180358).

| fn | LDD code | action |
|---|---|---|
| 0 | 0x8018013c | ThreadDesWrite 52-byte config (LDD+0x58) to a1 |
| 1 | 0x80180170 | KErrInUse(-14) if read/write pending; read 52 bytes from a1; 0x8017fe78: reject iTerminatorCount>4 or EBpsAutobaud (KErrNotSupported); PDD `ValidateConfig` (+0x1c); if rate/format changed and powered -> flush rings; copy; PDD `Configure` (+0x20) |
| 2 | 0x801801cc | PDD `Caps(TDes8&)` (+0x24) into 44-byte buf, ThreadRawWrite to a1 |
| 3 | 0x80180200 | return PDD `Signals()` (+0x14) |
| 4 | 0x80180214 | KErrArgument if set&clear overlap; PDD `SetSignals(set, clear)` (+0x18) |
| 5 | 0x80180250 | return bytes in RX ring |
| 6 | 0x8018025c | KErrInUse if busy; reset rings inside PDD DisableIrqs/RestoreIrqs (+0x28/+0x2c) |
| 7 | 0x8018029c | return RX ring size (16384) |
| 8 | 0x801802a4 | realloc RX ring (0x8017fa58), PDD +0x2c, +0x50/+0x54 |
| 9 | 0x801802e8 | 0x8017f984(1): state(+0x94)=3, PDD vtbl+0x0c(1) -> **power off**; state=0 |
| 10 | 0x801802d0 | return PDD vtbl+0x30(1) (not used by Hci) |
| 11 | 0x801802fc | iSleepEnabled=1; if a1: PDD vtbl+0x60(1) and arm idle timer a1 ms (0x8017e3a4); else default 100 ms |
| 12 | 0x8018033c | iSleepEnabled=0; cancel idle timer/DFC |
| 13,14 | 0x80180350 | no-op, KErrNone |
| other | 0x8018034c | KErrNotSupported |

Idle-sleep: DBtPowerHandler (0x8017e278) keeps a busy bitmask (+0x6c); when it reaches 0 an NTimer of
N ms fires, DFC `0x8017e25c` calls `0x8017f984(0)` -> PDD vtbl+0x0c(0) (= let chip sleep / drop BT_WAKE).
Any new activity calls PDD vtbl+0x08 (wake). Power-framework PowerDown -> `0x8017e20c` (PDD +0x0c(1)).

### DoCancel (`0x8017fcb4`)

mask 1 = read (complete KErrCancel), 2 = write (flush TX ring, PDD +0x2c), 4 = request 2, 8 = notify signals.

### PDD virtual interface used by the LDD (offsets in DBtPdd vtable, table at 0x8017e0cc)

| vtbl | DBtPdd impl | called from LDD | meaning (DComm analogue) |
|---|---|---|---|
| +0x08 | 0x8017ce9c | 0x8017f660 | Start / wake chip (GPIOs, power resource, re-arm RTS) |
| +0x0c | 0x8017cf80 | 0x8017f994 | Stop(TInt aFull): 0 = idle sleep, 1 = power off |
| +0x10 | 0x8017d1f4 | 0x8017e8f4, 0x8017fca0 | EnableTransmit |
| +0x14 | 0x8017d294 | 0x80180208, 0x80180394 | Signals() |
| +0x18 | 0x8017d2ec | 0x8017f81c, 0x8018022c | SetSignals(set, clear) |
| +0x1c | 0x8017d3a8 | 0x8017feb8 | ValidateConfig(const TCommConfigV01&) |
| +0x20 | 0x8017d41c | 0x8018008c | Configure(TCommConfigV01&) |
| +0x24 | 0x8017d650 | 0x801801d4 | Caps(TDes8&) |
| +0x28 | 0x8017d658 | 0x8018094c | DisableIrqs() |
| +0x2c | 0x8017d660 | 0x8017fadc, 0x80180290, 0x8017fda4 | RestoreIrqs(TInt) |
| +0x30 | 0x8017caf4 | 0x8017fa28, 0x801802d8 | Nokia: (TInt) - GPIO/power-resource toggle (uncertain) |
| +0x34 | 0x8017d670 | 0x8017f68c (DoCreate, unit&4) | Nokia: power-on sequence |
| +0x40 | 0x8017d878 | 0x8017ebc4, 0x8017f4d4, 0x8018055c | RX flow control (TBool on) |
| +0x48 | 0x8017da80 | 0x8017f48c, 0x8017f62c | TX ring drained notification |
| +0x50 | 0x8017df24 | 0x8017ea30, 0x8017faf0 | returns PDD+0x18c (DMA RX mode active) |
| +0x54 | 0x8017d9d4 | 0x8017f7f0, 0x8017fb04 | set RX buffer size / (re)start RX DMA |
| +0x58 | 0x8017d920 | 0x8017f830 | post-create init |
| +0x60 | 0x8017da04 | 0x80180314 | enable sleep mode in PDD |

(+0x38/+0x3c/+0x44/+0x4c/+0x5c are used PDD-internally.) The PDD calls back into the LDD through
`iLdd = PDD+0x08`: LDD vtbl +0x24 RxBlock, +0x28 TxBlock, +0x2c RxChar, +0x30 TxChar, +0x34 Wake,
+0x38 (state=4), +0x3c RX DFC kick, and it writes LDD field +0x9c directly (0x8017dec8 called with
`r0 = [pdd+8]` at 0x8017d6a0). LDD vtable: 0x80180aac; LDD object size 0x228.

## 4. bc02_uart1.PDD

* Classes: DPhysicalDeviceBt (name "BC02.Rap"), DBtPdd : DBtPddBase, DBtVariant; DFC queue "BT_driver".
* Hardware: OMAP UART with **DMA** (dma.dll TDmaChannel/DDmaRequest, `Epoc::AllocPhysicalRam`), GPIOs via
  egpio.dll (BT reset / BT_WAKE / HOST_WAKE interrupts), PowerResourceManager.dll (clocks/regulators),
  karap.dll (resource/latency handles). 3 exported patchable constants: 0x32, 0x41, 0x15 (exports 4/2/3).
* It contains its **own H4+ packet-length state machine** for RX (`0x8017bf40` / `0x8017bfb4`: type 2 ->
  4-byte header, 4 -> 2, 6 -> 1, 7 -> fixed; lengths rounded to even) used to decide DMA fragment sizes
  and to pass `endOfPacket` to `RxChar`.
* **No chip-specific HCI traffic**: no 0xFCxx/0xFDxx/0xFFxx or 0x0c03 constants or `01 xx fc` command
  templates in the PDD or LDD (scanned whole text). No TI HCILL (0x30-0x33 sleep bytes) handling, no
  0xFF36 / 0xFD0C. The PDD only does power sequencing, UART/DMA, RTS/CTS and wake lines.

## 5. Chip init performed by Hci.dll

### 5.1 H4+ negotiation (CHCTLUart)

Negotiation request built at `0x804e38f8`, sent with DoRequest(1):

```
804e3936: Append 0x06                     ; type = NEG
804e3946/394a: Append 0x08 or 0x0a        ; dlen (0x0a normally)
804e3956: Append 0x00                     ; NEG_REQ
804e3908-3974: baud = round(384000000.0 / [hctl+0x18]) -> 2 bytes LE   (double at 0x804e3b84)
804e3982/398a: Append 0, 0                ; unused
804e3998/399c: Append 'L'(0x4c) if [hctl+0x20]==1 else 'D'(0x44)   ; proto
804e39a4-39c4: Append ([hctl+0x14] % 1000) as 2 bytes LE  ; sysclk field (uncertain units)
804e39d0-39dc: Append 0xff, 0xff          ; unused2 (only for the 10-byte form)
```

-> `06 0a 00 <bdlo> <bdhi> 00 00 4c|44 <clk lo> <clk hi> ff ff` (12 bytes, matches Linux hci_nokia
`hci_nokia_neg_cmd`). 2 s timeout (0x1e8480 us, 0x804e3b8c).

Reply handling `0x804e3f54` (from RX type 6, payload = buf+2, len = dlen):

```
804e3f48: ldrb r1,[r1] ; cmp #0x20       ; NEG_ACK
804e3f78: DoControl(4, 0, KSignalRTS)    ; drop RTS
804e3f80: cmp r7, #12 ; ldrb [r6,#10] -> man_id (hctl+0x80) ; ldrb [r6,#11] -> ver_id (hctl+0x81)
          (len != 12 -> man_id = 0xf0, "no-neg" flag hctl+0x84 = 1)
804e3fbc..3ff4: SetBaud(rateIdx [hctl+0x1c], mode 1)  ; switch host UART to negotiated rate
804e401a: DoControl(6) ResetBuffers ; wait CTS (if [hctl+0x20] > 1)
804e403c: chip-manager callback -> start RF loader
```

So the expected chip reply is a type-6 packet with dlen 12: `06 0c 20 <baud 2> <x 2> <proto> <clk 2> <x 2> <man_id> <ver_id>`
(14 bytes, even).

Alive ping `0x804e38a8`: `07 02 55 00` (ALIVE_REQ). Reply handler `0x804e40d6` only checks the type
(content e.g. `07 02 cc 00` not verified).

### 5.2 RF loader (CRFLoader, start `0x804e634e`, step `0x804e5e14`, completion `0x804e5f1a`)

Chip selection from the negotiation reply (`0x804e6370`):

```
804e6372: man_id >> 4 == 0 ?  -> [+0x38] = 2  (H4+ / Broadcom family)
804e6380: man_id & 0xf == 4 ? -> BCM2048
804e6386: ver_id == 0x12     -> [+0x48] = 3 -> patch A1 (0x804e9761, 0x27f3 bytes)
804e63a0: ver_id == 0x0b     -> [+0x48] = 4 -> patch B0 (0x804e777e, 0x1fe3 bytes)
```

All scripts are concatenated **H4 command packets including the 0x01 type byte**, sent one per Command
Complete (`0x804e5eec`: len = byte[3]+4). Sequence for BCM2048 (state numbers in CRFLoader+0x14):

1. **state 7**: ISA query of the BD_ADDR from the modem (CBTIsaQuery/CInfoBTIDReadReq, isimessage.dll /
   iscapi.dll, parser `0x804e58d4`, resource 0x1b msg 0x18). No HCI traffic.
2. **state 2**: patch RAM download: 33x/40x `0xFC4C` Write_RAM (255-byte chunks; first chunk contains the
   "BCM2048xx Initialization Configuration" header) then `0xFC4E` Launch_RAM `ff ff ff ff`.
   (ver_id other than 0x0b/0x12 -> state 4 and the loader returns "done" without sending anything more -
   0x804e5f8e; uncertain whether that is treated as success.)
3. **state 8**: write BD_ADDR (`0x804e5a44`): BCM -> `01 01 fc 06 <6-byte addr>` (**0xFC01**, template at
   0x804e775c); non-BCM / no-neg -> CSR BCCMD `0xFC00 c2 02 00 0c 00 00 00 03 70 00 00 01 00 ...`
   (PS-key 0x0001 = PSKEY_BDADDR, template 0x804e7760).
4. B0 only, **state 15**: script E (0x804ebf54): `0xFC41`(16 bytes), 3x `0xFC0A`(9 bytes).
5. **state 12**: script F (0x804ebf8f): `0x0C43 00`, `0x0C47 00`, `0x0C24 0c 02 50` (Class of Device),
   `0xFC1C 00x5`, `0xFC1E 00x5`, `0xFC22 00`, `0xFC61 01 19 1c 19 19`, `0xFC0B bf ee 0f ce 98 39 00 00`.
6. **state 13**: `01 18 fc 06 00 00 00 09 3d 00` = **0xFC18 Update_UART_Baud_Rate 4,000,000**; on its
   Command Complete (`0x804e622c`) Hci reprograms the host UART: SetBaud(EBpsSpecial, mode 3 ->
   iSpecialRate 4000000).
7. **state 14**: script B: `0x0C1E 00 10 12 00` (Write_Inquiry_Scan_Activity).
8. Test mode only (loader flag set): script I: `0x0C1A 03`, `0x1803` (Enable DUT mode), `0x0C05 02 00 02`.

CSR path ([+0x38]=1, or man_id high nibble != 0): BCCMD (`0xFC00 c2 ...`) PS-key scripts J/K/L/M, BCCMD warm
reset (`0x804f0402`, varid 0x4002), version-string checks ("0381"/"0382"/"0380"/"04db"/"058 0"/"06cc" at
0x804e5bd2) - not relevant for a BCM target. A fallback script H (0x804ef7ed: 8x `0xFF26`, `0xFE08`,
`0xFE15`, `0x0C24`, `0x0C1C`, `0x0C1E`) is used when no chip type is known, and a large script G
(0x804ebfcc, 84 cmds: 68x `0xFF05`, `0xFE21/2F/30/37/38`, `0xFF01/61/83/88/89/90`) exists whose
selection path was not traced (likely another vendor's RAM patch; uncertain).

**No TI-specific commands** (0xFF36 baud, 0xFD0C sleep, .bts loading) were found; despite "BC02"/"Epoc TI"
naming, this build expects a **BCM2048 (man_id 0x04)** or a CSR BlueCore. No file names or ini keys are read
by Hci.dll.

### 5.3 Relation to HCI_Reset

Hci.dll itself never builds HCI_Reset; it only recognises the Command Complete for 0x0C03 (`0x804e314e`,
literal 0x804e31a0) to reset its command-credit queue. The RF-loader runs while the chip manager is
powering up, i.e. before Hci reports the transport ready to bt.prt, so the order is:
**power/RTS/CTS -> H4+ negotiation -> baud switch -> BD_ADDR (ISA) -> patch RAM -> FC01 -> vendor scripts ->
FC18 4 Mbit/s -> 0C1E -> (bt.prt) HCI_Reset + normal stack init**. The last arrow is inferred, not traced
inside bt.prt (uncertain).

## 6. Recommendation: write a replacement BC02.LDD (option a)

Reasons, from the code:

1. **The Nokia LDD hard-codes H4+ framing that a standard H4 chip will break.** TX: it appends a 0x00 pad byte
   to every odd-length packet (0x8017fc38, 0x8017e888) - a stock Broadcom chip in H4 mode treats that 0x00 as
   an invalid packet indicator. RX: it rounds every packet length up to even (0x8017e9d0, 0x8017f080), so with
   an unpadded H4 chip every odd-length event/ACL packet would swallow the next packet's type byte and the
   stream desynchronises. Keeping Nokia's LDD would force a replacement PDD to fake padding in both directions.
2. **Somebody has to answer H4+ negotiation (type 6) and alive (type 7) packets**; a stock chip will not. In a
   custom LDD this is a small, natural shim: swallow written type-6/7 packets and queue synthetic replies
   (`06 0c 20 ... man_id ver_id` / `07 02 cc 00`).
3. **The vendor-command problem is easiest to solve in the LDD too.** By choosing the fake `man_id`/`ver_id`
   the shim decides what Hci.dll sends: BCM2048 A1/B0 patch RAM, FC41/FC0A/FC1C/FC1E/FC22/FC61/FC0B, FC01 and
   FC18 would all be wrong for a different Broadcom part. The LDD can (i) report man_id 0x04 with an unknown
   ver_id, which on the traced path stops the loader before any vendor command (to be verified), or
   (ii) intercept those opcodes and return fake Command Complete events, while doing its own chip init
   (its own .hcd patch, BD_ADDR, baud) underneath.
4. **The channel interface Hci.dll actually uses is small**: Read(0), Write(1), request 2, Cancel masks 1/2,
   controls 0, 1, 3, 4, 6, 9, 11, 12 - DComm-style semantics with a 52-byte TCommConfigV01. The PDD interface
   is much larger and two-way: about 20 virtuals with Nokia-specific semantics, about 10 LDD callbacks, and a
   direct write to LDD+0x9c. Matching that ABI exactly (object layout, iLdd at PDD+8, DMA/byte-mode
   contracts) is more work and more fragile than implementing the channel.

Minimum the stand-in LDD must provide: name "BC02", TVersion >= 1.0.541 with major 1 (accept 1.0/1.1),
unit flags bit 2 (power on) / bit 3 (sleep); CommDD capability check optional; Read returns exactly one
packet with type byte; Write takes `(TDesC8*, TInt*)`; DoControl 0/1 accept TCommConfigV01 (map EBpsSpecial +
iSpecialRate 4000000 and EBps57600..4000000 to the UART-B driver or ignore them); DoControl 3 must report
KSignalCTS (bit 0) set, or Hci times out after 1 s; DoControl 4/6/9/11/12 may be no-ops / power control;
DoRequest 2 should complete (KErrNone or KErrGeneral); H4+ negotiation/alive emulation; strip nothing on RX
(the standard chip sends no padding, and Hci parses lengths from headers).

Uncertain / not traced: the exact unit/config word Hci passes; the sysclk field units; whether an unknown
ver_id really results in "success, no vendor commands"; when script G is used; the meaning of DoRequest 2 and
PDD vtbl+0x30.
