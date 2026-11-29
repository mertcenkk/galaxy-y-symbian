// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): BCM4330 Bluetooth bring-up and HCI transport.
//
// Bring-up (polled, thread context): powers the BCM4330's Bluetooth core, brings up UART-B (H4, 115200
// 8N1), HCI_Reset, patchram from the boot stub's staging (BCM4330.HCD), Write_BD_ADDR (BTADDR.TXT), then
// reads version, address and name. Runs bt.delay_s after boot (the probe), or when the BC02.LDD stand-in
// opens the transport first; a mutex makes it run once.
// Transport (interrupt driven, for bt/bc02ldd.cpp): UART-B IRQ 3, ISR fills a 16 KB RX ring and drains a
// 4 KB TX ring on THRE; the LDD gets a callback (from the ISR) and reads/writes the rings in its thread.
//
// Board facts (Linux arch/arm/mach-bcm215xx/board-totoro.c, plat-bcmap/bcm_rfkill.c, device.c,
// drivers/serial/8250.c, clock-21553.c):
//   - GPIO 21 BT_VREG (BCMBLT_VREG_GPIO, high = on), GPIO 20 BT_RST_N (BCMBLT_N_RESET_GPIO, low = reset).
//     rfkill "on": N_RESET low, VREG high, N_RESET high. "off": N_RESET low, VREG low.
//     GPIO 24 is WL_REG_ON only ("BT reset and WLAN reset are not shared").
//   - UART-B: 0x08821000, IRQ 3, 8250 with 4-byte stride (regshift 2), Broadcom UCR at +0x100
//     (PWR_DIS bit 6, PWR_STATE bit 4). Clocks: SYSCFG +0x11C (AHB) = 1, CLKPWR +0x5C bit 0,
//     rate = 156 MHz / M * N with N/M at CLKPWR +0x60/+0x64. SYSCFG IOCR3 (+0x1C) bit 12 forces it off.
//   - 32 kHz sleep clock: no GPIO (BCMBLT_AUX0_GPIO = -1), the PMU drives it.
//
// UART-B is not in the bootstrap's I/O slots: its page is mapped here with DPlatChunkHw.
// The probe runs on its own DFC thread so its busy RX polling blocks nobody else's queue. Results:
// "totoro BT:" log lines, breadcrumb word 53 (KCrumbBt below), "BT R" lines on the reboot chord.
//
// Board config: bt.enable=1 (default 0: no probe, and the transport refuses to open), bt.delay_s,
// bt.keep=1 leaves the chip powered after the probe (the transport keeps it on anyway), bt.patch=0.

#include <syborg_priv.h>

const TPhysAddr KUartBPhys = 0x08821000;
const TInt KBtVregGpio = 21;
const TInt KBtNResetGpio = 20;

const TUint KHoGpioIotr0 = 0x00;
const TUint KHoGpioGpor0 = 0x10;
const TUint KHoSysCfgIocr3 = 0x1C;
const TUint32 KIocr3UartBOff = 0x00001000;	// 8250.c uart_syscfg_mask[1]
const TUint KHoSysCfgUartBAhb = 0x11C;
const TUint KHoClkPwrUartAN = 0x54, KHoClkPwrUartAM = 0x58;
const TUint KHoClkPwrUartBEnable = 0x5C, KHoClkPwrUartBN = 0x60, KHoClkPwrUartBM = 0x64;
const TUint32 KUartPllHz = 156000000;
const TUint32 KBtBaud = 115200;

// 8250 registers, byte access, 4-byte stride
enum { KRbr = 0x00, KThr = 0x00, KDll = 0x00, KDlm = 0x04, KIer = 0x04, KIir = 0x08, KFcr = 0x08, KLcr = 0x0C,
	KMcr = 0x10, KLsr = 0x14, KMsr = 0x18, KUcr = 0x100 };
const TUint8 KLsrDr = 0x01, KLsrErr = 0x1E, KLsrThre = 0x20;
const TUint8 KIerRx = 0x01, KIerTx = 0x02, KIerLs = 0x04, KIirNone = 0x01;
const TInt KIntUartB = 3;
const TUint32 KRxRing = 16384, KTxRing = 4096;	// powers of two
const TUint32 KUcrPwrDis = 0x40, KUcrPwrState = 0x10;

// Breadcrumb word 53: 0xB7 << 24 | stage << 16 | error << 12 | (manufacturer & 0xFFF)
const TInt KCrumbBt = 53;
enum TBtStage { EStNone, EStMapped, EStPowered, EStUart, EStReset, EStPatched, EStVersion, EStAddr, EStName };
enum TBtErr { EErrNone, EErrMap, EErrUartPower, EErrTimeout, EErrStatus, EErrShort, EErrPatch };

// Patchram staging by the boot stub (assp-bcm21553/include/bcm21553.h BCM_BT_PATCH_*)
const TPhysAddr KBtPatchPhys = 0x81700000;
const TUint32 KBtPatchMagic = 0x31505442;	// "BTP1"
const TUint KBtPatchAddrOff = 0x10, KBtPatchAddrMax = 0x20, KBtPatchDataOff = 0x40;
const TUint32 KBtPatchDataMax = 0x00080000 - 0x40;	// the Wi-Fi staging follows at 0x81780000
const TUint16 KOpDownloadMinidriver = 0xFC2E, KOpLaunchRam = 0xFC4E, KOpWriteBdAddr = 0xFC01;
enum TBtPatch { EPatchNone, EPatchOk, EPatchFailed, EPatchOff, EPatchBad };	// none staged / ... / bt.patch=0 / bad header

static TLinAddr UartB;
static DPlatChunkHw* UartBChunk;
static TDfcQue* BtQue;
static TDfc* BtDfc;
static NTimer* BtTimer;
static TBool BtKeep;
static TInt BtStage;
static TInt BtErr;
static TUint32 BtManufacturer;
static TUint32 BtLsrErrors;
// what the probe learnt, kept for TotoroBtReport (the reboot chord prints it last, after the hang dump,
// because the probe's own lines have left the 8 KB log ring long before anyone reads it)
static TUint8 BtVer[8];			// HCI ver, HCI rev lo/hi, LMP ver, LMP sub lo/hi
static TUint8 BtAddr[6];		// little-endian, as the chip sends it
static char BtName[64];
static TInt BtFailStatus = -1;	// HCI status byte of the failed command, -1 none
static TUint32 BtProbeSec;		// seconds since boot when the probe finished
static TBool BtDone;
static TInt BtPatch = EPatchNone;
static TUint32 BtPatchBytes, BtPatchRecords, BtPatchDone, BtPatchMs;
static TUint16 BtRomSub;		// LMP subversion before the patch (ROM firmware)
static TBool BtAddrSet;
static TBool BtEnabled;
static DMutex* BtLock;			// one bring-up at a time (probe thread vs. the LDD's open)
static volatile TBool BtReady;	// chip powered, patched, UART-B up (polled mode until the transport opens)

// ---- transport state (ISR <-> LDD thread, single producer / single consumer rings) ----
static TUint8* RxBuf;
static TUint8* TxBuf;
static volatile TUint32 RxHead, RxTail, TxHead, TxTail;	// head: producer, tail: consumer
static TTotoroBtNotifyFn BtNotify;
static TAny* BtNotifyPtr;
static TBool BtOpen;
static STotoroBtStats BtStats;

static inline TUint8 Ub(TUint aOff) { return Reg8(UartB + aOff); }
static inline void SetUb(TUint aOff, TUint8 aVal) { SetReg8(UartB + aOff, aVal); }

static void Crumb()
	{
	VarCrumb(KCrumbBt, 0xB7000000u | ((TUint32)BtStage << 16) | ((TUint32)BtErr << 12) | (BtManufacturer & 0xFFF));
	}

static void Fail(TInt aErr)
	{
	BtErr = aErr;
	Crumb();
	}

// ---- GPIO bank 0 outputs (same scheme as totoro_backlight.cpp) ----------------------------------------
static void GpioOut(TInt aPin, TBool aHigh)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	TUint32 gpor = Reg32(KHwBaseGpio + KHoGpioGpor0);
	gpor = aHigh ? (gpor | (1u << aPin)) : (gpor & ~(1u << aPin));
	SetReg32(KHwBaseGpio + KHoGpioGpor0, gpor);
	const TUint iotrAddr = KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4;
	const TUint shift = (aPin & 15) * 2;
	SetReg32(iotrAddr, (Reg32(iotrAddr) & ~(3u << shift)) | (2u << shift));	// 10 = output
	NKern::RestoreInterrupts(irq);
	}

static TUint32 GpioDir(TInt aPin)
	{
	return (Reg32(KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4) >> ((aPin & 15) * 2)) & 3;
	}

static void ChipPower(TBool aOn)
	{
	GpioOut(KBtNResetGpio, EFalse);		// into reset first, both ways (bcm_rfkill.c)
	if (!aOn)
		{
		GpioOut(KBtVregGpio, EFalse);
		return;
		}
	GpioOut(KBtVregGpio, ETrue);
	NKern::Sleep(NKern::TimerTicks(20));	// regulator settle
	GpioOut(KBtNResetGpio, ETrue);
	NKern::Sleep(NKern::TimerTicks(100));	// ROM firmware boot before the UART listens
	}

// ---- UART-B -----------------------------------------------------------------------------------------
static TUint32 UartDivisor(TUint32 aN, TUint32 aM, TUint32 aBaud)
	{
	if (!aN || !aM || !aBaud)
		return 0;
	const TUint32 clk = (KUartPllHz / aM) * aN;		// bcm21553_uart_get_rate
	return (clk + 8 * aBaud) / (16 * aBaud);
	}

static TBool UartPowerUp()
	{
	SetReg32(KHwBaseSysCfg + KHoSysCfgUartBAhb, 1);
	SetReg32(KHwBaseClkPwr + KHoClkPwrUartBEnable, Reg32(KHwBaseClkPwr + KHoClkPwrUartBEnable) | 1);
	TUint32 n = Reg32(KHwBaseClkPwr + KHoClkPwrUartBN) & 0x1FF;
	TUint32 m = Reg32(KHwBaseClkPwr + KHoClkPwrUartBM) & 0x1FF;
	if (!n || !m)
		{
		// never set up by Linux: take UART-A's rate (59 MHz from 0x3B/0x9C on this phone)
		n = Reg32(KHwBaseClkPwr + KHoClkPwrUartAN) & 0x1FF;
		m = Reg32(KHwBaseClkPwr + KHoClkPwrUartAM) & 0x1FF;
		SetReg32(KHwBaseClkPwr + KHoClkPwrUartBN, n);
		SetReg32(KHwBaseClkPwr + KHoClkPwrUartBM, m);
		}
	SetReg32(KHwBaseSysCfg + KHoSysCfgIocr3, Reg32(KHwBaseSysCfg + KHoSysCfgIocr3) & ~KIocr3UartBOff);
	SetReg32(UartB + KUcr, Reg32(UartB + KUcr) & ~KUcrPwrDis);
	TInt spins = 0;
	while (!(Reg32(UartB + KUcr) & KUcrPwrState))
		{
		if (++spins > 200000)
			{
			Kern::Printf("totoro BT: UART-B power-up timeout, UCR %08x", Reg32(UartB + KUcr));
			return EFalse;
			}
		}
	const TUint32 div = UartDivisor(n, m, KBtBaud);
	SetUb(KIer, 0);
	SetUb(KLcr, 0x80);			// DLAB
	SetUb(KDll, (TUint8)div);
	SetUb(KDlm, (TUint8)(div >> 8));
	SetUb(KLcr, 0x03);			// 8N1
	SetUb(KFcr, 0x07);			// FIFOs on and reset
	SetUb(KMcr, 0x03);			// DTR | RTS: the chip may send
	Kern::Printf("totoro BT: UART-B N/M %d/%d, divisor %d, UCR %08x, LSR %02x, MSR %02x",
				 n, m, div, Reg32(UartB + KUcr), Ub(KLsr), Ub(KMsr));
	return ETrue;
	}

static void UartPowerDown()
	{
	SetReg32(UartB + KUcr, Reg32(UartB + KUcr) | KUcrPwrDis);
	SetReg32(KHwBaseSysCfg + KHoSysCfgIocr3, Reg32(KHwBaseSysCfg + KHoSysCfgIocr3) | KIocr3UartBOff);
	}

static void UartDrain()
	{
	TInt n = 0;
	while ((Ub(KLsr) & KLsrDr) && n < 4096)
		{
		(void)Ub(KRbr);
		++n;
		}
	if (n)
		Kern::Printf("totoro BT: drained %d stale bytes", n);
	}

static TBool UartPut(TUint8 aByte)
	{
	for (TInt i = 0; i < 100000; i++)
		{
		if (Ub(KLsr) & KLsrThre)
			{
			SetUb(KThr, aByte);
			return ETrue;
			}
		}
	return EFalse;
	}

// One byte with a deadline in microseconds of the 1 MHz GPT. Busy-polled (preemptible thread), or with
// aSleepy sleeping a tick whenever the FIFO is empty: only for replies that fit the 16-byte RX FIFO
// (Command Complete of a write: 7 bytes), so nothing is lost while the thread sleeps.
static TInt UartGet(TUint32 aDeadlineUs, TBool aSleepy)
	{
	for (;;)
		{
		const TUint8 lsr = Ub(KLsr);
		if (lsr & KLsrErr)
			++BtLsrErrors;
		if (lsr & KLsrDr)
			return Ub(KRbr);
		if ((TInt32)(TotoroPerfUs() - aDeadlineUs) >= 0)
			return -1;
		if (aSleepy)
			NKern::Sleep(1);
		}
	}

// Sleepy transmit: 16 bytes into the empty TX FIFO (LSR THRE), then sleep while it drains (1.4 ms at
// 115200), so a 52 KB patch costs ~5 s of wall time but almost no CPU.
static TBool UartWriteSleepy(const TUint8* aBuf, TInt aLen)
	{
	const TUint32 deadline = TotoroPerfUs() + 1000000;
	while (aLen > 0)
		{
		if (!(Ub(KLsr) & KLsrThre))
			{
			if ((TInt32)(TotoroPerfUs() - deadline) >= 0)
				return EFalse;
			NKern::Sleep(1);
			continue;
			}
		const TInt n = aLen < 16 ? aLen : 16;
		for (TInt i = 0; i < n; i++)
			SetUb(KThr, aBuf[i]);
		aBuf += n;
		aLen -= n;
		}
	return ETrue;
	}

// ---- HCI over H4 ------------------------------------------------------------------------------------
// Sends one command (0x01, opcode LE, length, params); waits for its Command Complete
// (0x04 0x0E len ncmd opcode-lo opcode-hi status ...). Returns the return-parameter length after the
// opcode (status first) in aRet, or a TBtErr.
static TInt HciCommand(TUint16 aOpcode, const TUint8* aParams, TInt aLen, TUint8* aRet, TInt aRetMax, TInt& aRetLen,
					   TBool aSleepy = EFalse)
	{
	TUint8 hdr[4] = { 0x01, (TUint8)aOpcode, (TUint8)(aOpcode >> 8), (TUint8)aLen };
	if (aSleepy)
		{
		if (!UartWriteSleepy(hdr, 4) || !UartWriteSleepy(aParams, aLen))
			return EErrTimeout;
		}
	else
		{
		for (TInt i = 0; i < 4; i++)
			if (!UartPut(hdr[i]))
				return EErrTimeout;
		for (TInt i = 0; i < aLen; i++)
			if (!UartPut(aParams[i]))
				return EErrTimeout;
		}
	const TUint32 deadline = TotoroPerfUs() + 500000;
	for (TInt events = 0; events < 8; events++)
		{
		TInt b;
		do	// resynchronise on the event packet indicator
			{
			b = UartGet(deadline, aSleepy);
			if (b < 0)
				return EErrTimeout;
			} while (b != 0x04);
		const TInt code = UartGet(deadline, aSleepy);
		const TInt plen = UartGet(deadline, aSleepy);
		if (code < 0 || plen < 0)
			return EErrTimeout;
		TUint8 p[255];
		for (TInt i = 0; i < plen; i++)
			{
			const TInt c = UartGet(deadline, aSleepy);
			if (c < 0)
				return EErrTimeout;
			p[i] = (TUint8)c;
			}
		if (code != 0x0E || plen < 4 || (p[1] | (p[2] << 8)) != aOpcode)
			{
			Kern::Printf("totoro BT: event %02x len %d (skipped)", code, plen);
			continue;
			}
		aRetLen = plen - 3;
		const TInt copy = aRetLen < aRetMax ? aRetLen : aRetMax;
		for (TInt i = 0; i < copy; i++)
			aRet[i] = p[3 + i];
		return p[3] == 0 ? EErrNone : EErrStatus;
		}
	return EErrTimeout;
	}

static TInt Command(TUint16 aOpcode, const char* aName, TUint8* aRet, TInt aRetMax, TInt aMinLen)
	{
	TInt len = 0;
	const TInt r = HciCommand(aOpcode, NULL, 0, aRet, aRetMax, len);
	if (r == EErrNone && len < aMinLen)
		{
		Kern::Printf("totoro BT: %s: %d bytes, want %d", aName, len, aMinLen);
		return EErrShort;
		}
	if (r != EErrNone)
		{
		BtFailStatus = len ? aRet[0] : -1;
		Kern::Printf("totoro BT: %s failed (%d, status %02x, LSR errors %d)", aName, r, len ? aRet[0] : 0, BtLsrErrors);
		}
	return r;
	}

static TInt HexDigit(TUint8 c)
	{
	if (c >= '0' && c <= '9') return c - '0';
	c |= 0x20;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
	}

// "00:11:22:AA:BB:CC" (separators optional) -> aAddr in HCI order (little-endian: CC BB AA 22 11 00)
static TBool ParseBdAddr(const TUint8* aText, TInt aLen, TUint8 aAddr[6])
	{
	TInt nibbles = 0;
	TUint8 be[6];
	for (TInt i = 0; i < aLen && nibbles < 12; i++)
		{
		const TInt d = HexDigit(aText[i]);
		if (d < 0)
			continue;
		be[nibbles / 2] = (nibbles & 1) ? (TUint8)((be[nibbles / 2] << 4) | d) : (TUint8)d;
		++nibbles;
		}
	if (nibbles != 12)
		return EFalse;
	for (TInt i = 0; i < 6; i++)
		aAddr[i] = be[5 - i];
	return ETrue;
	}

// Broadcom patchram (as libbt-vendor / brcm_patchram_plus): Download_Minidriver, then every HCD record
// (opcode LE, length, params: Write_RAM 0xFC4C ..., last Launch_RAM 0xFC4E) as an HCI command, then let the
// new firmware boot. The caller resets the chip afterwards. Also takes BTADDR.TXT's address (aAddr).
static TInt Patchram(TBool& aHaveAddr, TUint8 aAddr[6])
	{
	aHaveAddr = EFalse;
	if (!BoardConfigIntValue("bt.patch", 1))
		{
		BtPatch = EPatchOff;
		return EErrNone;
		}
	DPlatChunkHw* chunk = NULL;
	TInt r = DPlatChunkHw::New(chunk, KBtPatchPhys, 0x100000, EMapAttrSupRo | EMapAttrCachedMax);
	if (r != KErrNone)
		{
		Kern::Printf("totoro BT: map patch area failed %d", r);
		BtPatch = EPatchBad;
		return EErrNone;		// not fatal: the ROM firmware still works
		}
	const TLinAddr base = chunk->LinearAddress();
	const TUint32* hdr = (const TUint32*)base;
	const TUint8* data = (const TUint8*)(base + KBtPatchDataOff);
	r = EErrNone;
	if (hdr[0] != KBtPatchMagic)
		{
		Kern::Printf("totoro BT: no staged patch (magic %08x): sd boot with BCM4330.HCD on the card", hdr[0]);
		BtPatch = EPatchNone;
		goto out;
		}
	if (hdr[3] && hdr[3] <= KBtPatchAddrMax)
		aHaveAddr = ParseBdAddr((const TUint8*)(base + KBtPatchAddrOff), hdr[3], aAddr);
	if (!hdr[1])
		{
		BtPatch = EPatchNone;
		goto out;
		}
	{
	const TUint32 len = hdr[1];
	TUint32 sum = 0;
	if (len <= KBtPatchDataMax)
		for (TUint32 i = 0; i < len; i++)
			sum += data[i];
	if (len > KBtPatchDataMax || sum != hdr[2])
		{
		Kern::Printf("totoro BT: staged patch bad (len %d, sum %08x, want %08x)", len, sum, hdr[2]);
		BtPatch = EPatchBad;
		goto out;
		}
	BtPatchBytes = len;
	// every record must fit before anything goes to the chip
	for (TUint32 off = 0; off < len; )
		{
		if (off + 3 > len || off + 3 + data[off + 2] > len)
			{
			Kern::Printf("totoro BT: patch record %d truncated at %d", BtPatchRecords, off);
			BtPatch = EPatchBad;
			goto out;
			}
		off += 3 + data[off + 2];
		++BtPatchRecords;
		}
	const TUint32 t0 = TotoroPerfUs();
	TUint8 ret[16];
	TInt rlen = 0;
	r = HciCommand(KOpDownloadMinidriver, NULL, 0, ret, sizeof(ret), rlen, ETrue);
	if (r != EErrNone)
		{
		Kern::Printf("totoro BT: Download_Minidriver failed %d", r);
		BtPatch = EPatchFailed;
		r = EErrPatch;
		goto out;
		}
	NKern::Sleep(NKern::TimerTicks(50));
	for (TUint32 off = 0; off < len; )
		{
		const TUint16 op = (TUint16)(data[off] | (data[off + 1] << 8));
		const TInt plen = data[off + 2];
		r = HciCommand(op, data + off + 3, plen, ret, sizeof(ret), rlen, ETrue);
		if (r != EErrNone && !(op == KOpLaunchRam && r == EErrTimeout))	// some ROMs never answer Launch_RAM
			{
			Kern::Printf("totoro BT: patch record %d (op %04x, %d bytes at %d) failed %d", BtPatchDone, op, plen, off, r);
			BtPatch = EPatchFailed;
			r = EErrPatch;
			goto out;
			}
		off += 3 + plen;
		++BtPatchDone;
		}
	NKern::Sleep(NKern::TimerTicks(250));		// the patched firmware boots (libbt-vendor waits 200 ms)
	UartDrain();
	BtPatchMs = (TotoroPerfUs() - t0) / 1000;
	BtPatch = EPatchOk;
	r = EErrNone;
	Kern::Printf("totoro BT: patchram %d bytes, %d records in %d ms", BtPatchBytes, BtPatchDone, BtPatchMs);
	}
out:
	chunk->Close(NULL);
	return r;
	}

// Bring the chip up (polled). aKeep: leave it powered on success (BtReady). Caller holds BtLock.
static void Probe(TBool aKeep)
	{
	BtStage = EStNone;
	BtErr = EErrNone;
	BtFailStatus = -1;
	BtPatch = EPatchNone;
	BtPatchBytes = BtPatchRecords = BtPatchDone = BtPatchMs = 0;
	BtAddrSet = EFalse;
	BtName[0] = 0;
	Kern::Printf("totoro BT: before: GPOR0 %08x (VREG %d, RST_N %d), dir %d/%d, IOCR3 %08x, UARTB clk %d ahb %d",
				 Reg32(KHwBaseGpio + KHoGpioGpor0), (Reg32(KHwBaseGpio + KHoGpioGpor0) >> KBtVregGpio) & 1,
				 (Reg32(KHwBaseGpio + KHoGpioGpor0) >> KBtNResetGpio) & 1, GpioDir(KBtVregGpio),
				 GpioDir(KBtNResetGpio), Reg32(KHwBaseSysCfg + KHoSysCfgIocr3),
				 Reg32(KHwBaseClkPwr + KHoClkPwrUartBEnable), Reg32(KHwBaseSysCfg + KHoSysCfgUartBAhb));

	TInt r = KErrNone;
	if (!UartBChunk)
		{
		r = DPlatChunkHw::New(UartBChunk, KUartBPhys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
		if (r != KErrNone)
			{
			UartBChunk = NULL;
			Kern::Printf("totoro BT: map UART-B failed %d", r);
			Fail(EErrMap);
			return;
			}
		UartB = UartBChunk->LinearAddress();
		}
	BtStage = EStMapped;

	ChipPower(ETrue);
	BtStage = EStPowered;
	Crumb();

	if (!UartPowerUp())
		{
		Fail(EErrUartPower);
		ChipPower(EFalse);
		return;
		}
	BtStage = EStUart;
	UartDrain();

	TUint8 ret[255];
	TUint8 addr[6];
	TBool haveAddr;
	if ((r = Command(0x0C03, "HCI_Reset", ret, sizeof(ret), 1)) != EErrNone)
		goto done;
	BtStage = EStReset;
	Crumb();

	// ROM firmware's version, to compare with the patched one
	if (Command(0x1001, "Read_Local_Version", ret, sizeof(ret), 9) == EErrNone)
		BtRomSub = (TUint16)(ret[7] | (ret[8] << 8));
	if ((r = Patchram(haveAddr, addr)) != EErrNone)
		goto done;
	if (BtPatch == EPatchOk && (r = Command(0x0C03, "HCI_Reset (patched)", ret, sizeof(ret), 1)) != EErrNone)
		goto done;
	if (haveAddr)
		{
		TInt rlen = 0;
		r = HciCommand(KOpWriteBdAddr, addr, 6, ret, sizeof(ret), rlen);
		BtAddrSet = r == EErrNone;
		if (!BtAddrSet)
			Kern::Printf("totoro BT: Write_BD_ADDR failed %d (status %02x)", r, rlen ? ret[0] : 0);
		r = EErrNone;		// not fatal: the chip keeps its default address
		}
	BtStage = EStPatched;
	Crumb();

	// status, HCI ver, HCI rev(2), LMP ver, manufacturer(2), LMP subversion(2)
	if ((r = Command(0x1001, "Read_Local_Version", ret, sizeof(ret), 9)) != EErrNone)
		goto done;
	BtManufacturer = ret[5] | (ret[6] << 8);
	BtVer[0] = ret[1]; BtVer[1] = ret[2]; BtVer[2] = ret[3]; BtVer[3] = ret[4];
	BtVer[4] = ret[7]; BtVer[5] = ret[8];
	Kern::Printf("totoro BT: HCI %d rev %04x, LMP %d sub %04x, manufacturer %04x%s",
				 ret[1], ret[2] | (ret[3] << 8), ret[4], ret[7] | (ret[8] << 8), BtManufacturer,
				 BtManufacturer == 0x000F ? " (Broadcom)" : "");
	BtStage = EStVersion;
	Crumb();

	if ((r = Command(0x1009, "Read_BD_ADDR", ret, sizeof(ret), 7)) != EErrNone)
		goto done;
	for (TInt i = 0; i < 6; i++)
		BtAddr[i] = ret[1 + i];
	Kern::Printf("totoro BT: BD_ADDR %02x:%02x:%02x:%02x:%02x:%02x",
				 ret[6], ret[5], ret[4], ret[3], ret[2], ret[1]);
	BtStage = EStAddr;
	Crumb();

	if ((r = Command(0x0C14, "Read_Local_Name", ret, sizeof(ret), 2)) != EErrNone)
		goto done;
	{
	TInt i = 0;
	for (; i < (TInt)sizeof(BtName) - 1 && i + 1 < (TInt)sizeof(ret) && ret[1 + i]; i++)
		BtName[i] = (ret[1 + i] >= 0x20 && ret[1 + i] < 0x7F) ? (char)ret[1 + i] : '?';
	BtName[i] = 0;
	Kern::Printf("totoro BT: local name \"%s\"", BtName);
	}
	BtStage = EStName;

done:
	if (r != EErrNone)
		Fail(r);
	else
		{
		BtErr = EErrNone;
		Crumb();
		}
	BtReady = r == EErrNone && aKeep;
	Kern::Printf("totoro BT: bring-up %s at stage %d (crumb %08x, LSR errors %d), chip %s",
				 r == EErrNone ? "OK" : "failed", BtStage, Reg32(KHwBaseScratch + KHoCrumb + 4 * KCrumbBt),
				 BtLsrErrors, BtReady ? "on" : "off");
	if (!BtReady)
		{
		UartPowerDown();
		ChipPower(EFalse);
		}
	}

// Bring-up once: under BtLock, and only if not already up. Thread context.
static TInt BringUp(TBool aKeep)
	{
	NKern::ThreadEnterCS();
	Kern::MutexWait(*BtLock);
	if (!BtReady)
		{
		Probe(aKeep);
		BtProbeSec = SyborgInterrupt::TickCount / 1024;
		BtDone = ETrue;		// every exit of Probe(), failures included
		}
	const TInt r = BtReady ? KErrNone : (BtErr == EErrNone ? KErrNone : KErrNotReady);
	Kern::MutexSignal(*BtLock);
	NKern::ThreadLeaveCS();
	return r;
	}

// ---- interrupt-driven transport --------------------------------------------------------------------
// UART-B ISR: drain RX into the ring, refill the TX FIFO from the ring, tell the LDD.
static void BtIsr(TAny*)
	{
	++BtStats.iIrqs;
	TBool tell = EFalse;
	for (TInt guard = 0; guard < 64; guard++)
		{
		if (Ub(KIir) & KIirNone)
			break;
		TUint8 lsr;
		while ((lsr = Ub(KLsr)) & KLsrDr)
			{
			if (lsr & KLsrErr)
				++BtStats.iLsrErrors;
			const TUint8 c = Ub(KRbr);
			const TUint32 h = RxHead;
			if (h - RxTail >= KRxRing)
				++BtStats.iRxOverflow;
			else
				{
				RxBuf[h & (KRxRing - 1)] = c;
				RxHead = h + 1;
				++BtStats.iRxBytes;
				}
			tell = ETrue;
			}
		if (lsr & KLsrErr)
			++BtStats.iLsrErrors;
		if (lsr & KLsrThre)
			{
			TUint32 t = TxTail;
			const TUint32 h = TxHead;
			for (TInt n = 0; n < 16 && t != h; n++, t++)
				SetUb(KThr, TxBuf[t & (KTxRing - 1)]);
			BtStats.iTxBytes += t - TxTail;
			TxTail = t;
			if (t == h)
				{
				SetUb(KIer, KIerRx | KIerLs);	// nothing left: no THRE interrupts
				tell = ETrue;
				}
			}
		}
	if (tell && BtNotify)
		(*BtNotify)(BtNotifyPtr);
	}

extern "C" EXPORT_C STotoroBtStats* TotoroBtStats()
	{
	return &BtStats;
	}

extern "C" EXPORT_C TInt TotoroBtOpen(TTotoroBtNotifyFn aNotify, TAny* aPtr)
	{
	if (!BtEnabled)
		return KErrNotSupported;		// bt.enable=0
	if (BtOpen)
		return KErrInUse;
	TInt r = BringUp(ETrue);
	if (r != KErrNone || !BtReady)
		{
		Kern::Printf("totoro BT: transport open failed (bring-up %d, error %d)", r, BtErr);
		return r != KErrNone ? r : KErrNotReady;
		}
	UartDrain();
	RxHead = RxTail = TxHead = TxTail = 0;
	BtNotifyPtr = aPtr;
	BtNotify = aNotify;
	BtOpen = ETrue;
	++BtStats.iOpens;
	SetUb(KIer, KIerRx | KIerLs);
	Interrupt::Enable(KIntUartB);
	Kern::Printf("totoro BT: transport open (UART-B IRQ %d)", KIntUartB);
	return KErrNone;
	}

extern "C" EXPORT_C void TotoroBtClose()
	{
	if (!BtOpen)
		return;
	Interrupt::Disable(KIntUartB);
	SetUb(KIer, 0);
	const TInt irq = NKern::DisableAllInterrupts();
	BtNotify = NULL;
	BtNotifyPtr = NULL;
	BtOpen = EFalse;
	NKern::RestoreInterrupts(irq);
	Kern::Printf("totoro BT: transport closed (chip stays on), rx %d tx %d overflow %d",
				 BtStats.iRxBytes, BtStats.iTxBytes, BtStats.iRxOverflow);
	}

extern "C" EXPORT_C TInt TotoroBtRead(TUint8* aBuf, TInt aMax)
	{
	TUint32 t = RxTail;
	const TUint32 h = RxHead;
	TInt n = 0;
	for (; n < aMax && t != h; n++, t++)
		aBuf[n] = RxBuf[t & (KRxRing - 1)];
	RxTail = t;
	return n;
	}

extern "C" EXPORT_C TInt TotoroBtWrite(const TUint8* aBuf, TInt aLen)
	{
	if (!BtOpen)
		return KErrNotReady;
	TUint32 h = TxHead;
	TInt n = 0;
	for (; n < aLen && h - TxTail < KTxRing; n++, h++)
		TxBuf[h & (KTxRing - 1)] = aBuf[n];
	TxHead = h;
	if (n)
		{
		const TInt irq = NKern::DisableAllInterrupts();
		SetUb(KIer, KIerRx | KIerLs | KIerTx);	// THRE interrupt starts (or continues) the drain
		NKern::RestoreInterrupts(irq);
		}
	return n;
	}

extern "C" EXPORT_C TInt TotoroBtTxPending()
	{
	return (TInt)(TxHead - TxTail);
	}

// The probe's result again, for the reboot chord (totoro_input.cpp): lines "BT R ...".
// Reads only statics the probe wrote; safe from any thread, the probe finishes long before.
extern "C" EXPORT_C void TotoroBtReport()
	{
	if (!BtQue)
		{
		Kern::Printf("BT R: probe off (bt.enable=0)");
		return;
		}
	if (!BtDone)
		{
		Kern::Printf("BT R: probe not finished, stage %d", BtStage);
		return;
		}
	Kern::Printf("BT R: %s at stage %d, error %d, HCI status %d, LSR errors %d, %d s after boot, chip %s",
				 BtErr == EErrNone ? "OK" : "failed", BtStage, BtErr, BtFailStatus, BtLsrErrors, BtProbeSec,
				 BtReady ? "on" : "off");
	static const char* const KPatch[] = { "none staged", "OK", "FAILED", "off (bt.patch=0)", "bad staging" };
	Kern::Printf("BT R: patch %s: %d bytes, %d/%d records, %d ms; ROM sub %04x; BD_ADDR from card %s",
				 KPatch[BtPatch], BtPatchBytes, BtPatchDone, BtPatchRecords, BtPatchMs, BtRomSub,
				 BtAddrSet ? "set" : "not set");
	if (BtStage >= EStVersion)
		Kern::Printf("BT R: HCI %d rev %04x, LMP %d sub %04x, manufacturer %04x",
					 BtVer[0], BtVer[1] | (BtVer[2] << 8), BtVer[3], BtVer[4] | (BtVer[5] << 8), BtManufacturer);
	if (BtStage >= EStAddr)
		Kern::Printf("BT R: BD_ADDR %02x:%02x:%02x:%02x:%02x:%02x",
					 BtAddr[5], BtAddr[4], BtAddr[3], BtAddr[2], BtAddr[1], BtAddr[0]);
	if (BtStage >= EStName)
		Kern::Printf("BT R: name \"%s\"", BtName);
	const STotoroBtStats& s = BtStats;
	Kern::Printf("BT R: transport %s, opens %d, irqs %d, rx %d tx %d bytes, overflow %d, LSR errors %d",
				 BtOpen ? "open" : "closed", s.iOpens, s.iIrqs, s.iRxBytes, s.iTxBytes, s.iRxOverflow, s.iLsrErrors);
	Kern::Printf("BT R: LDD to client %d, from client %d, vendor answered %d, negotiations %d, alive %d, ACL %d, bad type %d",
				 s.iToClient, s.iFromClient, s.iVendor, s.iNegotiations, s.iAlive, s.iAcl, s.iBadType);
	// recent HCI items, oldest first, 6 per line: C=host command, V=vendor answered here, E=event, N/A=H4+
	const TUint32 n = s.iHistoryPos < (TUint32)KBtHistory ? s.iHistoryPos : (TUint32)KBtHistory;
	for (TUint32 i = 0; i < n; i += 6)
		{
		char line[6][12];
		for (TUint32 j = 0; j < 6; j++)
			{
			line[j][0] = 0;
			if (i + j >= n)
				continue;
			const TUint32 v = s.iHistory[(s.iHistoryPos - n + i + j) % KBtHistory];
			const TUint32 k = v >> 24;
			const char tag = k == 1 ? 'C' : k == 2 ? 'V' : k == 4 ? 'E' : k == 6 ? 'N' : k == 7 ? 'A' : '?';
			static const char hex[] = "0123456789abcdef";
			char* p = line[j];
			*p++ = tag;
			for (TInt sh = (k == 4 ? 20 : 12); sh >= 0; sh -= 4)	// E: code + opcode, C/V: opcode
				*p++ = hex[(v >> sh) & 0xF];
			*p = 0;
			}
		Kern::Printf("BT R: hci %s %s %s %s %s %s", line[0], line[1], line[2], line[3], line[4], line[5]);
		}
	}

static void BtDfcFn(TAny*)
	{
	BringUp(BtKeep);	// no-op if the LDD already brought the chip up
	}

static void BtTimerFn(TAny*)
	{
	BtDfc->Add();		// from the timer ISR
	}

void TotoroBtInit()
	{
	if (!BoardConfigIntValue("bt.enable", 0))
		return;
	BtKeep = BoardConfigIntValue("bt.keep", 0) != 0;
	const TInt delayS = BoardConfigIntValue("bt.delay_s", 10);
	_LIT(KBtQueName, "TotoroBt");
	TInt r = Kern::DfcQCreate(BtQue, 27, &KBtQueName);
	if (r != KErrNone)
		{
		Kern::Printf("totoro BT: DFC queue %d", r);
		return;
		}
	BtDfc = new TDfc(BtDfcFn, NULL, BtQue, 1);
	BtTimer = new NTimer(BtTimerFn, NULL);
	RxBuf = (TUint8*)Kern::Alloc(KRxRing);
	TxBuf = (TUint8*)Kern::Alloc(KTxRing);
	_LIT(KBtLockName, "TotoroBtLock");
	if (!BtDfc || !BtTimer || !RxBuf || !TxBuf || Kern::MutexCreate(BtLock, KBtLockName, KMutexOrdGeneral0) != KErrNone)
		{
		Kern::Printf("totoro BT: init out of memory");
		return;
		}
	r = Interrupt::Bind(KIntUartB, BtIsr, NULL);	// enabled by TotoroBtOpen
	if (r != KErrNone)
		Kern::Printf("totoro BT: bind IRQ %d failed %d", KIntUartB, r);
	BtEnabled = r == KErrNone;
	BtStage = EStNone;
	BtErr = EErrNone;
	Crumb();
	BtTimer->OneShot(NKern::TimerTicks(delayS * 1000), EFalse);
	Kern::Printf("totoro BT: BCM4330 probe in %d s (UART-B, GPIO %d VREG, GPIO %d RST_N)%s",
				 delayS, KBtVregGpio, KBtNResetGpio, BtKeep ? ", keep on" : "");
	}
