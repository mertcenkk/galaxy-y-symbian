# BCM4330 SDIO firmware download / boot / first CDC ioctl — spec from bcmdhd (Linux 2.6.35 Samsung tree)

> **Provenance (2026-11-22):** read from the Linux 2.6.35 Samsung `bcmdhd` sources (`~/linux-ref-kernel/drivers/net/wireless/bcmdhd`,
> file:line given throughout). Nothing here is copied code; the firmware/nvram files are only described (sizes, format),
> not reproduced. Handset facts confirmed so far: chip ID `16434330`, ChipClockCSR `0x21` needed before backplane reads.
> The 4330 core bases and RAM size quoted from memory are unverified: `totoro_wifi.cpp` walks the EROM and computes them.

All paths relative to `~/linux-ref-kernel/drivers/net/wireless/bcmdhd/` unless noted. `file:line` = source location.
"bp" = backplane address. F1 4-byte access = CMD53 on F1 at `(A & 0x7FFF) | 0x8000` after setting window regs 0x1000A..C to `A & 0xFFFF8000`.

---

## 0. Call order in bcmdhd (overview)

1. `si_buscore_prep` (siutils.c:143-173): ChipClockCSR=0x28, poll ALPAV, ChipClockCSR=0x21, 65 us delay, F1 0x1000F (SDIOPULLUP)=0.
2. `ai_scan` EROM walk (aiutils.c:120-312); `si_buscore_setup` disables ARM core (siutils.c:286-290).
3. ccrev>=20: chipcommon gpiopullup/gpiopulldown = 0 (siutils.c:439-445).
4. Drive strength (hndpmu.c:115-196), `si_socram_size` → ramsize (dhd_sdio.c:5512), SDIOD `corecontrol |= CC_BPRESEN` (dhd_sdio.c:5533).
5. `dhdsdio_probe_init`: CCCR IOEN = 0x02 (F1 only) (dhd_sdio.c:5615); ChipClockCSR = 0 (dhd_sdio.c:5624).
6. `dhdsdio_download_firmware` (dhd_sdio.c:5691): clkctl(CLK_AVAIL) → `_dhdsdio_download_firmware` (6064): download_state(TRUE) → code file → nvram → download_state(FALSE) → clkctl(CLK_SDONLY).
7. `dhd_bus_init` (dhd_sdio.c:3070): HT clock, FORCE_HT, tosbmailboxdata, IOEN F2, wait IORDY, hostintmask, watermark.
8. `dhd_prot_init` (dhd_cdc.c:2500): first ioctl is actually `WLC_GET_REVINFO` (98) (dhd_cdc.c:2509), "ver" comes later in `dhd_preinit_ioctls` (dhd_linux.c:3226-3229). Any GET works as a first ioctl.

---

## 1. Core discovery on AI backplane (EROM)

Chip ID reg = chipcommon+0x00 at `SI_ENUM_BASE` 0x18000000 (hndsoc.h:45). Type = bits 31:28 (CID_TYPE_MASK sbchipc.h:334), 1 = SOCI_AI (hndsoc.h:147). Core count = bits 27:24 (CID_CC_MASK sbchipc.h:332) → 6 on our chip.

**EROM base**: `erombase = R32(chipcommon + eromptr)` (aiutils.c:126). `eromptr` is the field after `clkdiv2, PAD[2]` in `chipcregs_t` (sbchipc.h ~185) → offset **0xFC** (counted field-by-field: clkdiv2 0xF0, PAD 0xF4/0xF8, eromptr 0xFC). On SDIO the value is used directly as a bp address (aiutils.c:143-145). Scan limit = erombase + `ER_REMAPCONTROL` 0xE00 bytes (aiutils.c:153, aidmp.h:47).

**Entry formats** (aidmp.h:54-112), each a 32-bit LE word read sequentially:
- `ER_VALID`=bit0; tag = `ent & ER_TAG(0xE)`: `ER_CI`=0 (component), `ER_MP`=2 (master port), `ER_ADD`=4 (address descriptor; matched with `ER_TAG1`=0x6), `ER_END`=0xE. End marker = `0x0000000F` (`ER_END|ER_VALID`).
- **CIA** (first CI word): mfg = bits 31:20 (CIA_MFG), **core id = bits 19:8** (CIA_CID_MASK 0x000FFF00), class bits 7:4.
- **CIB** (second CI word): rev = bits 31:24, nsw = 23:19, nmw = 18:14, nsp = 13:9, nmp = 8:4 (aidmp.h:72-81).
- **MPD**: tag 2; mp bits 7:4, mui bits 15:8 — just skipped (aiutils.c:213-222).
- **ASD (ADD)**: addr = bits 31:12 (`AD_ADDR_MASK`), sp (slave port #) bits 11:8, st (type) bits 7:6: 0x00 SLAVE, 0x40 BRIDGE, 0x80 SWRAP, 0xC0 MWRAP; size field bits 5:4: 0→4K,1→8K,2→16K (size = 0x1000 << sz), 3 = `AD_SZ_SZD` → next word is size descriptor (`SD_SZ_MASK` 0xFFFFF000, `SD_SG32` bit3 → one more word = size high); `AD_AG32` bit3 → next word is address high (aiutils.c:79-111).

**get_erom_ent(mask, match)** (aiutils.c:45-76): read words, skip entries with VALID=0, stop on END, stop when `(ent & mask) == match`; with mask 0 return the very next word.
**get_asd(sp, ad, st)** (aiutils.c:79-111): read next valid word; if not (tag1==ER_ADD && sp field==sp && st field==st) → push back (ptr--) and return 0.

**ai_scan loop per component** (aiutils.c:157-305):
1. `cia = get_erom_ent(ER_TAG, ER_CI)`; if END → done. `cib = next word` (must also have tag CI).
2. Skip if (mfg==0x43B ARM && cid==DEF_AI_COMP) or nsp==0. If nmw+nsw==0 → skip (OOB router special case).
3. Skip nmp MPD words.
4. First slave ASD (sp 0, st SLAVE) → **core register base** `coresba` (aiutils.c:225-240). (If it is a BRIDGE → component is not counted.)
5. Consume further sp0 slave ASDs (j=1.. until 0), then for sp 1..nsp-1 all slave ASDs.
6. For i<nmw: MWRAP ASD; i==0 → **wrapper base** `wrapba` (aiutils.c:267-280).
7. For i<nsw: SWRAP ASD on sp `(nsp==1?0:1)+i`; if nmw==0 && i==0 → wrapper base (aiutils.c:283-297).
8. numcores++.

**Compact runtime algorithm (our driver)**:
```
p = R32(0x18000000+0xFC); lim = p + 0xE00
loop: w = next valid word; if w==0x0000000F break; if (w&0xE)!=0 continue  // look for CIA
  cia=w; cib=R32(p); p+=4
  cid=(cia>>8)&0xFFF; rev=cib>>24; nmw=(cib>>14)&0x1F; nsw=(cib>>19)&0x1F; nmp=(cib>>4)&0x1F; nsp=(cib>>9)&0x1F
  if nsp==0 || nmw+nsw==0: continue   (subsequent non-CI words get skipped by the CIA search anyway)
  skip nmp valid words
  then iterate valid words while (w&0x6)==4 (ASD): st=w&0xC0; base=w&0xFFFFF000;
     first st==0x00 → regbase (if first is 0x40 BRIDGE → not a real core);
     first st==0xC0 (if nmw>0) or first st==0x80 (if nmw==0) → wrapbase;
     consume extra words: if w&8 (AG32) skip 1; if ((w>>4)&3)==3 read SZD, if SZD&8 skip 1
```
(The pushback/ordering in ai_scan is equivalent: slave ASDs come first, then MWRAP, then SWRAP.)

**Core IDs** (hndsoc.h): chipcommon `CC_CORE_ID` 0x800 (:80), SOCRAM `SOCRAM_CORE_ID` 0x80E (:94), D11 0x812 (:98), PMU 0x827 (:119), SDIO device `SDIOD_CORE_ID` 0x829 (:121), ARM CM3 `ARMCM3_CORE_ID` 0x82A (:122). dhd tries ARM7S 0x825 first then CM3 (dhd_sdio.c:2797-2798); 4330 has CM3. Confirmed IDs: 0x800, 0x80E, 0x829, 0x82A.

**4330 bases**: not hardcoded in bcmdhd (always EROM). From memory of old brcmfmac `sdio_chip.c` (UNVERIFIED, use only as cross-check): CC 0x18000000/wrap 0x18100000, SDIOD 0x18002000/0x18102000, ARM CM3 0x18003000/0x18103000, SOCRAM 0x18004000/0x18104000, ramsize 0x48000. Pattern is always: wrapper = SI_WRAP_BASE 0x18100000 (hndsoc.h:47) + same 4K slot. Do the EROM walk and log it.

---

## 2. AI core control (wrapper "aidmp" registers)

Offsets in `aidmp_t` (aidmp.h:116-185, counted): `ioctrlset` 0x400, `ioctrlclear` 0x404, **`ioctrl` 0x408**, `iostatus` 0x500, `ioctrlwidth` 0x700, **`resetctrl` 0x800**, **`resetstatus` 0x804**. Bits: `AIRC_RESET` = 1 (aidmp.h:363); ioctrl `SICF_FGC` 0x0002, `SICF_CLOCK_EN` 0x0001 (hndsoc.h:154-155); core-specific bits `SICF_CORE_BITS` 0x3FFC.

All are 32-bit bp accesses (window = wrapbase & 0xFFFF8000, F1 addr = (wrapbase+off)&0x7FFF | 0x8000).

**ai_core_disable(bits)** (aiutils.c:565-586):
```
if (R32(wrap+0x800) & 1) return;          // already in reset
W32(wrap+0x408, bits); (void)R32(wrap+0x408); delay 10us;
W32(wrap+0x800, 1); delay 1us;
```
**ai_core_reset(bits, resetbits)** (aiutils.c:590-612):
```
ai_core_disable(bits|resetbits);
W32(wrap+0x408, bits|FGC|CLOCK_EN /*=bits|3*/); (void)R32(wrap+0x408);
W32(wrap+0x800, 0); delay 1us;
W32(wrap+0x408, bits|CLOCK_EN /*=bits|1*/); (void)R32(wrap+0x408); delay 1us;
```
**ai_iscoreup** (aiutils.c:469-479): `(ioctrl & 3) == 1 && (resetctrl & 1) == 0`.

dhd always passes **bits=0, resetbits=0**: ARM disable `si_core_disable(sih, 0)` (dhd_sdio.c:2804), SOCRAM reset `si_core_reset(sih,0,0)` (dhd_sdio.c:2816), ARM start `si_core_reset(sih,0,0)` (dhd_sdio.c:2865). (si_* → ai_* dispatch: siutils.c:915-934.)

---

## 3. Download state

### RAM size (`si_socram_size`, siutils.c:1734-1790; called once at attach dhd_sdio.c:5512)
SOCRAM regs (sbsocram.h:41-60): `coreinfo` 0x00, `extracoreinfo` 0x08, `bankidx` 0x10, `bankinfo` 0x40.
1. If SOCRAM not up → `ai_core_reset(0,0)` (siutils.c:1757-1758); afterwards, if it wasn't up, `ai_core_disable(0)` again (:1785-1786).
2. `corerev` = CIB rev. `nb = (coreinfo>>4)&0xF` (SRCI_SRNB), `bsz = coreinfo&0xF`, `lss = (coreinfo>>20)&0xF`, `SR_BSZ_BASE`=14 (sbsocram.h:98-117).
   - rev 0: `1 << (16 + (coreinfo&0xF))`
   - rev 1..2: `(1 << (14+bsz)) * nb`
   - rev 3..7 or 12: `if lss: nb--; size = nb * (1<<(bsz+14)); if lss: size += 1<<((lss-1)+14)` (:1768-1776)
   - else (rev 8-11, >=13): `for i<nb: W32(bankidx, i | (0<<8)); size += 8192 * ((R32(bankinfo) & 0x3F) + 1)` (siutils.c:1593-1603, 1777-1781; SZBASE 8192 sbsocram.h:182, SZMASK 0x3F :157, MEMTYPE_SHIFT 8 :160, RAM=0 :162).
   - Expected for 4330: 0x48000 (294912) — verify.
`bus->ramsize = orig_ramsize` (dhd_sdio.c:5516); `dhd_dongle_memsize` = 0 (dhd_sdio.c:5238) so no shrink. RAM is at **bp 0x00000000** (firmware is written at offset 0: dhd_sdio.c:5952 `dhdsdio_membytes(bus, TRUE, offset, ...)` with offset starting 0).

### dhdsdio_download_state(TRUE) (dhd_sdio.c:2794-2830)
1. `alp_only = TRUE`.
2. Select ARM CM3; `ai_core_disable(0)` (ARM held in reset).
3. Select SOCRAM; `ai_core_reset(0,0)`.
4. If ramsize: write 32-bit 0 to bp `ramsize-4` (clears old length token / shared ptr) (2824-2830).
5. Return to SDIOD core (2880-2881; only affects dhd's cached core, no bus op).
No reset vector write, no bankidx write besides the size computation, no "remap".

### Firmware + nvram (dhd_sdio.c:6080-6125)
- Firmware: raw file streamed in `MEMBLOCK`=2048-byte chunks (dhd_sdio.c:86) to bp 0, 2048, 4096,... (5951-5960). No header parsing, no TRX.
- NVRAM: see §5.

### dhdsdio_download_state(FALSE) (dhd_sdio.c:2831-2876)
1. Select SOCRAM; require `ai_iscoreup` (2838).
2. `dhdsdio_write_vars` (vars + length token at ramsize-4) (2844).
3. Select SDIOD core; `W32(sdiod+0x20 intstatus, 0xFFFFFFFF)` (clear all, write-1-to-clear) (2855).
4. Select ARM CM3; `ai_core_reset(0,0)` → CM3 runs from RAM (comment 2792: "default is RAM boot") (2865).
5. `alp_only = FALSE`; busstate = DHD_BUS_LOAD.
Then `dhdsdio_clkctl(CLK_SDONLY)` → ChipClockCSR = 0 (dhd_sdio.c:5701, 641-651).

### Our firmware file
`bcm4330_sta.bin`: 212,209 bytes, raw Cortex-M3 image: word0 = 0x00000000, word1 (reset vector) = 0x00009AE5 (Thumb), words 2-7 = 0x000099CD (default handlers). Ends with ASCII "...Version: 5.90.100.250 CRC: a75078aa Date: Mon 2011-07-25 ..." + 2 bytes; no header/trailer to strip. Size not a multiple of 4 (212209 % 4 = 1). Last chunk = 212209 − 103·2048 = 1265 bytes; Linux rounds each transfer up to a multiple of 4 (bcmsdh_sdmmc.c:918-919) → pad last chunk to 1268 with zeros.

---

## 4. Memory writes (`dhdsdio_membytes`, dhd_sdio.c:1764-1815)

```
sdaddr = A & 0x7FFF
dsize  = ((sdaddr + size) & 0xFFFF8000) ? (0x8000 - sdaddr) : size     // first piece up to window end
set window(A)                                                             // 0x1000A=(A>>8)&0x80, 0x1000B=(A>>16), 0x1000C=(A>>24) (dhd_sdio.c:523-535; sbsdio.h:48-50,139-141)
loop: bcmsdh_rwdata(write, sdaddr, data, dsize)
      size-=dsize; if size: A+=dsize; set window(A); sdaddr=0; dsize=min(0x8000,size)
finally: restore window to bcmsdh cached sbwad (enumeration space)
```
Note dhd's own `dhdsdio_set_siaddr_window` writes all 3 bytes every time (no caching) (523-535); bcmsdh's cached version is at bcmsdh.c:377-402.

`bcmsdh_rwdata` (bcmsdh.c:568-585): F1, **address = (sdaddr & 0x7FFF) | 0x8000** (`SBSDIO_SB_ACCESS_2_4B_FLAG`, sbsdio.h:135), incrementing address, width 4. So yes, the 0x8000 flag is used for multi-byte RAM transfers too.

Split into CMD53s (Linux mmc core, `drivers/mmc/core/sdio_io.c`, not bcmdhd):
- `sdio_io_rw_ext_helper` (sdio_io.c:300-321+): if CCCR multi-block supported and size > max_byte_size: block-mode commands of `cur_blksize` blocks while remainder > blksize (≤511 blocks/cmd), then the remainder in byte mode in chunks ≤ max_byte_size; `sdio_max_byte_size` = min(host limits, func max_blksize, 512) (sdio_io.c:188-199).
- F1 block size set to **64** (bcmsdh_sdmmc.c:157-158), F2 to `sd_f2_blocksize` **512** (bcmsdh_sdmmc.c:65,170-171).
- So a 2048-byte chunk at F1 = 1 CMD53 block mode, 32 blocks × 64 (blocks = remainder/blksize while remainder > blksize; a lone 64-byte tail would go byte mode); the final 1268-byte chunk = 19 blocks (1216) + 52 bytes byte mode.
- Each transfer length rounded up to 4 bytes (bcmsdh_sdmmc.c:918-919).
- `SBSDIO_BYTEMODE_DATALEN_MAX` 64 (sbsdio.h:160) is defined but unused. Safe choice for us: F1 byte mode ≤ 64 bytes per CMD53, or block mode with 64-byte blocks.

**CMD53 argument** (SDIO spec): bit31 R/W (1=write), bits30:28 function, bit27 block mode, bit26 OP code (1 = incrementing address), bits25:9 register address (17 bits), bits8:0 count (bytes in byte mode, 0 = 512; blocks in block mode).
- F1 byte-mode write of n≤64 bytes to bp A (window already = A & ~0x7FFF):
  `arg = 0x80000000 | (1<<28) | (0<<27) | (1<<26) | (((A & 0x7FFF) | 0x8000) << 9) | n`
- F1 block-mode write of k×64 bytes: `0x80000000 | (1<<28) | (1<<27) | (1<<26) | (addr17 << 9) | k` (k ≤ 511; window must not be crossed: dhd chunks never cross a 32 KB window because they start at 0 and are 2048-aligned).
- F2 is not used during download; `bus->blocksize` (F2 512) is only used for frame roundup (dhd_sdio.c:5653-5661, 1331-1337).

---

## 5. NVRAM

Pipeline: `dhdsdio_download_nvram` (dhd_sdio.c:5993-6061) → `process_nvram_vars` (bcmutils.c:1920-1965) → `dhdsdio_downloadvars` (dhd_sdio.c:2120-2151, stores buffer) → `dhdsdio_write_vars` (dhd_sdio.c:2692-2780, at download_state(FALSE)).

`process_nvram_vars` (bcmutils.c:1933-1964): drop every `\r`; `#` starts a comment until `\n`; `\n` with column 0 (empty line / after comment-only line) dropped; other `\n` → NUL; all other bytes copied verbatim (no whitespace trimming!). Result length rounded up to multiple of 4 if that fits in the original length; rest of buffer zero-filled.

`dhdsdio_download_nvram`: `len` rounded up to 4 again (6035-6037), `buf[len] = 0`, `varsz = len + 1` (6038-6041) (file read limit `MAX_NVRAMBUF_SIZE` 4096, dhd_sdio.c:87).

`dhdsdio_write_vars`:
```
varsize = ROUNDUP(varsz, 4)                  // = len + 4  (2704)
varaddr = (ramsize - 4) - varsize            // (2705)
[PR85623WAR only if sdpcmrev==7 && (varaddr & 0x3C)==0x3C && varsize>4: varsize+=4, varaddr-=4]  (2708-2714)
write zero-padded vars (varsize bytes) at varaddr     (2716-2724)
varsize = (orig_ramsize - 4) - varaddr                (2759)
words = varsize / 4
token = (~words << 16) | (words & 0xFFFF)             (2768-2769)
W32(orig_ramsize - 4, token)                          (2776-2777)
```

**Our nvram.txt** (1229 bytes, CRLF line endings, 13 comment lines, 47 `key=value` lines, no spaces in lines, last line newline-terminated): processed = **732** bytes (already %4==0) → len 732, varsz 733, **varsize 736**. With ramsize 0x48000: **varaddr = 0x47D1C**, words = 184 (0xB8), **token = 0xFF4700B8** at bp **0x47FFC**. (varaddr & 0x3C = 0x1C, so the PR85623 WAR would not trigger even on sdpcmrev 7.) Memory layout: [0x47D1C..0x47FF7] = 732 bytes NUL-separated vars + 4 zero bytes (double-NUL terminator), [0x47FFC] = token.

---

## 6. After release: waiting for firmware

### dhd_bus_init (dhd_sdio.c:3070-3181)
1. `dhdsdio_clkctl(CLK_AVAIL)` with alp_only=FALSE → `dhdsdio_htclk(on)`: ChipClockCSR = `SBSDIO_HT_AVAIL_REQ` **0x10** (dhd_sdio.c:557,562; sbsdio.h:110), then poll until `SBSDIO_CLKAV(v, FALSE)` = HT avail: `(v & 0xC0) == 0xC0` (sbsdio.h:118-122), timeout `PMU_MAX_TRANSITION_DLY` 1,000,000 us (dhd_sdio.c:125, 604-618). (Note: during download dhd used ChipClockCSR=0x08 ALP_AVAIL_REQ, dhd_sdio.c:557; our 0x21 forced-ALP setup comes from si_buscore_prep and is equivalent/stronger.)
2. `saveclk = CSR; CSR = saveclk | SBSDIO_FORCE_HT (0x02)` (3097-3101).
3. `W32(sdiod + 0x48 tosbmailboxdata, SDPCM_PROT_VERSION(4) << 16)` = **0x00040000** (3108-3109; bcmsdpcm.h:51-52,91; sbsdpcmdev.h:94).
4. CCCR 0x02 IOEN = 0x06 (F1|F2) (3110-3112; sdio.h:64,97-98).
5. Poll CCCR 0x03 IORDY until == 0x06, timeout `DHD_WAIT_F2RDY` 3000 ms (dhd_sdio.c:116, 3115-3119). F2 ready is raised by the running firmware (SDIOD corecontrol `CC_F2RDY` bit2, sbsdpcmdev.h:165) — **this is the real "firmware up" signal dhd uses.**
6. If ready: `W32(sdiod + 0x24 hostintmask, HOSTINTMASK)` = `I_HMB_SW_MASK | I_CHIPACTIVE` = **0x200000F0** (dhd_sdio.c:460, 3134-3141; sbsdpcmdev.h:191,209); F1 0x10008 watermark = 8 (dhd_sdio.c:342, 3143; sbsdio.h:44). Else IOEN = 0x02 (F2 disabled again).
7. CSR = saveclk (drop FORCE_HT, keep HT request) (3169).

### SDIO device core regs (sbsdpcmdev.h:68-95)
`corecontrol` 0x00, `corestatus` 0x04 (bit2 CS_F2ENABLED), **`intstatus` 0x20**, **`hostintmask` 0x24**, `intmask` 0x28, **`tosbmailbox` 0x40**, `tohostmailbox` 0x44, **`tosbmailboxdata` 0x48**, **`tohostmailboxdata` 0x4C**.
intstatus bits (sbsdpcmdev.h:181-211, bcmsdpcm.h:59-62): `I_HMB_FC_STATE` 0x10, `I_HMB_FC_CHANGE` 0x20, **`I_HMB_FRAME_IND` 0x40**, **`I_HMB_HOST_INT` 0x80**, I_WR_OOSYNC 0x100, I_RD_OOSYNC 0x200, I_XMTDATA_AVAIL 0x800000, I_SBINT 0x10000000, I_CHIPACTIVE 0x20000000. Write-1-to-clear (dhd acks with `W_SDREG(newstatus, &regs->intstatus)` dhd_sdio.c:4492-4505).
Mailbox (`dhdsdio_hostmail`, dhd_sdio.c:4313-4409): on I_HMB_HOST_INT read `tohostmailboxdata`, then ack `W32(tosbmailbox, SMB_INT_ACK=0x2)` (bcmsdpcm.h:45). Data bits (bcmsdpcm.h:74-84): NAKHANDLED 0x01, **DEVREADY 0x02**, FC 0x04, **FWREADY 0x08**, FWHALT 0x10, version = bits 23:16 (must be 4).
Polled dhd mode = `dhdsdio_dpc` (4412-4664): read intstatus & hostintmask, ack, handle FC_CHANGE, HOST_INT→hostmail, FRAME_IND→readframes.

### sdpcm_shared (dhdsdio_readshared, dhd_sdio.c:1819-1866; debug-only in dhd)
- `addr = R32(ramsize - 4)`. Invalid if `addr == 0` or it still looks like the length token: `((~addr >> 16) & 0xFFFF) == (addr & 0xFFFF)` (1836).
- Struct `sdpcm_shared_t` at addr (bcmsdpcm.h:258-267): `flags, trap_addr, assert_exp_addr, assert_file_addr, assert_line, console_addr, msgtrace_addr, brpt_addr` (8 × u32 LE).
- `flags & 0xFF` = version; dhd expects `SDPCM_SHARED_VERSION` 1 (bcmsdpcm.h:249-250), also accepts 3 (dhd_sdio.c:1854). Flags 0x100 ASSERT_BUILT, 0x200 ASSERT, **0x400 TRAP** (firmware crashed; trap_addr valid) (bcmsdpcm.h:251-256).

### Simplest reliable "alive" check with polled CMD52/CMD53
1. After ARM reset-release: request HT: CSR=0x10, poll `(CSR & 0xC0)==0xC0` (≤1 s).
2. Poll `R32(ramsize-4)` every ~10 ms (≤2 s) until it is ≠ 0xFF4700B8, ≠ 0, not token-shaped, and < ramsize → firmware wrote the sdpcm_shared pointer. Read 32 bytes there: `(flags & 0xFF) ∈ {1,3}` and `!(flags & 0x400)` ⇒ running, not trapped.
3. Then do dhd_bus_init steps 2-7; **IORDY == 0x06** is the definitive handshake. Optionally read intstatus: expect I_HMB_HOST_INT (0x80) with tohostmailboxdata having DEVREADY/FWREADY and version 4 (ack with 0x2 to tosbmailbox, clear 0x80 in intstatus).

---

## 7. First ioctl over F2

### SDPCM TX frame (dhd_bus_txctl, dhd_sdio.c:1298-1449)
Header = 4-byte HW tag + 8-byte SW header = `SDPCM_HDRLEN` 12 (dhd_sdio.c:98; sbsdpcmdev.h:291; bcmsdpcm.h:126).
- bytes 0-1: `len` (LE16) = total frame length incl. 12-byte header and any doff pad (1316, 1355).
- bytes 2-3: `~len` (LE16) (1356).
- SW header as LE32 at byte 4 (1359-1361): `seq | (chan << 8) | (doff << 24)`:
  - byte4 = tx_seq (0..255, starts 0: dhd_sdio.c:3062; incremented after successful send: 1426-1428)
  - byte5 = channel (low nibble; 0 = control `SDPCM_CONTROL_CHANNEL`, bcmsdpcm.h:129) | flags (high nibble)
  - byte6 = nextlen (0 on TX)
  - byte7 = doff = data offset from frame start = 12 (+ alignment pad if dhd_alignctl inserted one; we use 0 pad)
- bytes 8-11: 0 (1362) (RX: byte8 = fc bits, byte9 = **window/tx_max**, byte10 = version, byte11 unused; bcmsdpcm.h:117-124).
- Length rounding (1330-1341): if `len > blocksize(512)` and pad ≤ roundup(512) → pad to multiple of 512; else pad to multiple of `DHD_SDALIGN` 32 (dhd.h:138); then to 4 (forcealign TRUE, dhd_sdio.c:5241). The HW tag keeps the unpadded length; the pad bytes are just sent.
- Credit: send only if `TXCTLOK`: `(u8)(tx_max - tx_seq) != 0 && !((u8)(tx_max - tx_seq) & 0x80)` (dhd_sdio.c:389-391). `tx_max` is only learned from RX headers byte9 (`SDPCM_WINDOW_VALUE`, 4108, 4153-4159; sanity: ignored if `(u8)(txmax - tx_seq) > 0x40`). Initially tx_max=0 (struct zeroed), so dhd defers the ctl frame to the DPC until a received frame grants credit (1364-1384, 4590-4627).
- Write: `bcmsdh_send_buf(F2, F2SYNC)` → F2 CMD53, **address 0x8000** ((sbwad & 0x7FFF) | 0x8000, bcmsdh.c:551-559), Linux uses incrementing mode for writes (bcmsdh_sdmmc.c:933-940). ≤512 bytes → one byte-mode CMD53 (F2 max byte size 512); >512 → 512-byte blocks + byte remainder.
- On error: CMD52 abort F2 (CCCR 0x06 = 2), F1 0x1000D FRAMECTRL = `SFC_WF_TERM` 0x02, poll F1 0x1001A/0x10019 (WFRAMEBC hi/lo) == 0 (1402-1424; sbsdio.h:51,54-55; sbsdpcmdev.h:264).

### CDC header (bcmcdc.h:34-62; dhdcdc_query_ioctl dhd_cdc.c:127-212)
16 bytes LE: `cmd` u32, `len` u32 (buffer length host wants back = length of the input buffer), `flags` u32, `status` u32.
flags = `(reqid << 16) | (ifidx << 12) | (action << 1)`; `CDCF_IOC_SET` 0x02 (action SET=1, WL_IOCTL_ACTION_SET wlioctl.h:745), `CDCF_IOC_ERROR` 0x01 (reply), ID mask 0xFFFF0000 (dhd_cdc.c:156-163). reqid is pre-incremented (first = 1).
Bytes sent = `16 + len`, capped at `CDC_MAX_MSG_SIZE` = ETHER_MAX_LEN 1518 (bcmcdc.h:42; proto/ethernet.h:58; dhd_cdc.c:88-99).
`WLC_GET_VAR` = 262 = 0x106, `WLC_SET_VAR` 263, `WLC_GET_REVINFO` 98, `WLC_IOCTL_SMLEN` 256 (wlioctl.h:1100-1101, 936, 820). iovar buffer = `"name\0" + params` (bcm_mkiovar bcmutils.c:1681-1697); dhd's "ver" uses a `char buf[WLC_IOCTL_SMLEN]` (dhd_linux.c:2930-2990 range, 3226-3229).

### Exact request: GET "ver", len 256, reqid 1, tx_seq 0
Frame length = 12 + 16 + 256 = 284 = 0x011C; sent length padded to 288 (32-align).
```
off  bytes
0x00 1C 01 E3 FE              HW tag: len=0x011C, ~len=0xFEE3
0x04 00 00 00 0C              seq=0, chan=0 (control), nextlen=0, doff=12
0x08 00 00 00 00              reserved
0x0C 06 01 00 00              cdc.cmd   = 262 (WLC_GET_VAR)
0x10 00 01 00 00              cdc.len   = 256
0x14 00 00 01 00              cdc.flags = 0x00010000 (id=1, if=0, GET)
0x18 00 00 00 00              cdc.status
0x1C 76 65 72 00              "ver\0"
0x20 .. 0x11B  00 ...         rest of 256-byte buffer (zeros)
0x11C .. 0x11F 00 00 00 00    alignment pad (not counted in len)
```
F2 CMD53 write, byte mode, count 288: `arg = 0x80000000 | (2<<28) | (0<<27) | (1<<26) | (0x8000<<9) | 288` = **0xA5000120**. (If the controller/card misbehaves with counts not a power of 2, pad to 512 and use 1 block of 512 with F2 FBR block size = 512 — dhd does this only for len>512.)

### Receiving the reply (dhdsdio_dpc / dhdsdio_readframes / dhdsdio_read_control)
1. Poll `R32(sdiod+0x20)` until `& I_HMB_FRAME_IND (0x40)` (FRAME_AVAIL_MASK, rxint_mode HMB_RXINT: dhd_sdio.c:453-454, 5534). Ack by writing the bits back (4492-4505). Handle 0x80 (mailbox) as above.
2. Read **32 bytes** (`firstread` = DHD_FIRSTREAD 32, dhd_sdio.c:91,343) from F2 addr 0x8000 (Linux: fixed-address `sdio_readsb`, bcmsdh_sdmmc.c:941-945) (4061-4062): CMD53 read byte mode count 32 = `arg = (2<<28) | (0x8000<<9) | 32` (OP=0 fixed) = 0x21000020.
3. `len = LE16[0]`, `check = LE16[2]`. `len|check == 0` → no more frames (4084-4087). `(u16)~(len ^ check) != 0` → bad header: FRAMECTRL=SFC_RF_TERM(0x01), wait RFRAMEBC (0x1001C/0x1001B)==0 (dhdsdio_rxfail 3183-3240). `len < 12` → skip.
4. seq = byte4, chan = byte5 & 0x0F, nextlen = byte6 (×16 = next frame length hint), doff = byte7 (must be 12..len), fc = byte8, **tx_max = byte9** (4104-4159). Update rx_seq.
5. chan 0 (control) → `dhdsdio_read_control` (3243-3340): if len > 32, read remaining `rdlen = len - 32` rounded up to 32 (or to 512 if >512) and 4, from F2 (3279-3313). Payload = `frame[doff .. len)`; payload starts with the 16-byte CDC header.
6. Match (dhdcdc_cmplt / query_ioctl, dhd_cdc.c:117-121, 179-208): `CDC_IOC_ID(flags) == reqid`; result data follows the CDC header; if `flags & 0x01` (ERROR) → `status` holds the (negative) BCME error. The "ver" reply data is an ASCII string ("wl0: ... version 5.90.100.250 ...").
7. chan 1 = event, chan 2 = data, chan 3 = glom: read the rest (len−32, padded to 32) and discard for now. Keep reading headers until `len|check == 0`.
8. Credit: the first received frame (any channel, possibly a header-only credit frame) gives tx_max. dhd never sends a ctl frame without credit.

---

## 8. 4330-specific / attach quirks — must / can skip

| Item | Source | Minimal driver |
|---|---|---|
| CSR 0x28 → wait ALPAV → 0x21, 65 us | siutils.c:143-168 | **Must** (already done) |
| F1 0x1000F SDIOPULLUP = 0 | siutils.c:172 | Do (cheap) |
| ARM core disable at attach | siutils.c:286-290 | Covered by download_state(TRUE) |
| chipcommon gpiopullup (0x58) / gpiopulldown (0x5C) = 0 if ccrev>=20 | siutils.c:439-445 | Do (cheap) |
| SDIO drive strength: only if `cccaps & CC_CAP_PMU` (0x10000000, CC+0x04) and pmurev (`pmucapabilities` CC+0x604 & 0xFF) == 12: `W32(CC+0x650,1); v=R32(CC+0x654); v=(v&~0x3800)|(3<<11); W32(CC+0x654,v)` (6 mA default → table entry 8 mA sel 3) | hndpmu.c:115-196, 154-157; dhd_linux.c:389; sbchipc.h:249,268-269,356,862 | Optional; do it if CMD53 errors at high clock |
| SDIOD corecontrol |= CC_BPRESEN (0x2) | dhd_sdio.c:5533; sbsdpcmdev.h:164 | Optional (SDIO reset → backplane reset) |
| IOEN = F1 only before download, CSR=0 | dhd_sdio.c:5615, 5624 | Optional |
| PR85623WAR (sdpcmrev 7, varaddr&0x3C==0x3C) | dhd_sdio.c:2708-2714 | Not triggered with our nvram |
| 4330 serial console chipcontrol bit3 | dhd_sdio.c:2188-2197 (DHD_DEBUG iovar) | Skip |
| SOCDEVRAM 4330 remap | dhd_sdio.c:2354-2367 (iovar) | Skip |
| HW_OOB GPIO setup | siutils.c:368-379 (43362 only) | Skip |
| No PMU res mask / PLL programming for 4330 in this tree (hndpmu.c is only drive strength) | hndpmu.c | Nothing to do |
| No sr_enable / save-restore in this tree | — | Skip |
| `dhd_dongle_memsize` RAM shrink | dhd_sdio.c:5517, 5238 (=0) | Skip |

---

## Open risks
1. **Initial tx credit**: dhd sends no ctl frame until an RX header supplies tx_max (dhd_sdio.c:389-391,1364). If no frame/FRAME_IND appears after F2 ready, try reading a header anyway (may be a header-only credit frame), else send with seq 0 (firmware window is usually >0).
2. **ramsize**: the 0x48000 value and SOCRAM rev are from memory (brcmfmac); compute from SOCRAM registers. A wrong ramsize = wrong vars/token location = firmware won't find nvram (typically hangs/traps silently).
3. **Core bases** for 4330 not in this tree; the brcmfmac values in §1 are unverified — use the EROM walk.
4. **Clock**: dhd downloads with CSR=0x08 (ALP_AVAIL_REQ) after CSR=0 in probe_init; we stay on 0x21. After ARM release, switch to 0x10 (HT request) and wait for 0xC0; leaving FORCE_ALP set could hold the chip in ALP and stall firmware PLL bring-up (untested).
5. **Byte-mode lengths**: F1 64 / F2 512 assumption; if a 288-byte F2 byte-mode write fails on our SDHCI, use 32/64-byte multiples or 512-byte block mode (set FBR2 block size 0x210/0x211 = 512).
6. **sdpcm_shared check** relies on firmware writing the pointer at ramsize-4 early; IORDY F2 is the authoritative signal used by dhd.
