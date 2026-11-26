/*
 * totoro (Samsung GT-S5360, BCM21553) SD card media driver: SDIO3, polled PIO,
 * READ-ONLY. Original code (MIT), part of symbian-s5360.
 *
 * The SD protocol code is assp-bcm21553/src/sd.c (verified on the handset:
 * capacity, MBR, FAT32 and root directory all matched Linux), moved to the
 * kernel's linear I/O slots. Standard SDHCI 2.0 core (Arasan, v0x8101).
 *
 * Read-only unless the card is on the write allowlist: KWritableCids holds
 * the factory-unique CIDs (as Linux shows them in
 * /sys/block/mmcblk0/device/cid) of cards the user has dedicated to Symbian.
 * Any other card, including the user's data card, gets
 * KMediaAttWriteProtected and every write is refused before a command is sent.
 * CMD24/CMD25 (single/multi-block write) are used only for allowlisted cards; format is never
 * supported (cards come formatted from the PC).
 *
 * Reports the first MBR partition, so F32 mounts it as a FAT drive.
 */

#include <drivers/locmedia.h>
#include <platform.h>
#include <variantmediadef.h>
#include <syborg.h>

_LIT(KPddName, "Media.MEDSD");
_LIT(KSdDriveName, "SD");

const TInt KSdLocalDrive = NVMEM1_DRIVELIST;		// local drive 1 (Syborg's NVMem slot)
static const TInt SdDriveNumbers[1] = { KSdLocalDrive };

// ---- SDHCI on SDIO3 -----------------------------------------------------
const TUint KHoClkPwrSdio3Enable	= 0x1CC;
const TUint KHoSysCfgSdio3AhbClkEn	= 0x154;

enum
	{
	ESdhcBlockSize = 0x04, ESdhcBlockCount = 0x06, ESdhcArgument = 0x08,
	ESdhcTransferMode = 0x0C, ESdhcCommand = 0x0E, ESdhcResp0 = 0x10,
	ESdhcBuffer = 0x20, ESdhcPresentState = 0x24, ESdhcHostControl = 0x28,
	ESdhcPowerControl = 0x29, ESdhcClockControl = 0x2C, ESdhcTimeout = 0x2E,
	ESdhcSoftReset = 0x2F, ESdhcIntStatus = 0x30, ESdhcIntEnable = 0x34,
	ESdhcIntSignal = 0x38, ESdhcCapabilities = 0x40
	};
const TUint32 KStateCmdInhibit = 1u << 0, KStateDatInhibit = 1u << 1, KStateCardInserted = 1u << 16;
const TUint32 KStateDat0 = 1u << 20;		// DAT0 line level: low while the card is programming
const TUint32 KIntCmdComplete = 1u << 0, KIntXferComplete = 1u << 1, KIntBufWriteReady = 1u << 4, KIntBufReadReady = 1u << 5;

// Write allowlist: CIDs exactly as Linux prints /sys/block/mmcblk0/device/cid
// (128-bit hex, CRC byte included). Empty = every card is read-only.
static const char* const KWritableCids[] =
	{
	"035344534436344785e2e51714017b00",	// SanDisk SD64G, dedicated to Symbian, FAT32 "SYMBIANRW" (2026-11-15)
	0	// terminator; add dedicated cards above this line
	};
const TUint32 KIntError = 1u << 15, KIntErrMask = 0xFFFF0000u;
const TUint8 KResetCmd = 1 << 1, KResetDat = 1 << 2;
const TUint16 KClkIntEn = 1 << 0, KClkIntStable = 1 << 1, KClkSdEn = 1 << 2;
const TUint KRspNone = 0, KRsp136 = 1, KRsp48 = 2, KRsp48B = 3;
const TUint KCmdCrc = 1 << 3, KCmdIdx = 1 << 4, KCmdData = 1 << 5;
const TUint KR1 = KRsp48 | KCmdCrc | KCmdIdx, KR1B = KRsp48B | KCmdCrc | KCmdIdx;
const TUint KR2 = KRsp136 | KCmdCrc, KR3 = KRsp48, KR6 = KR1, KR7 = KR1;
const TInt KSdSpinMax = 2000000;

static inline TUint32 Sd32(TUint aOff)            { return Reg32(KHwBaseSdio3 + aOff); }
static inline void SetSd32(TUint aOff, TUint32 v) { SetReg32(KHwBaseSdio3 + aOff, v); }
static inline TUint16 Sd16(TUint aOff)            { return *(volatile TUint16*)(KHwBaseSdio3 + aOff); }
static inline void SetSd16(TUint aOff, TUint16 v) { *(volatile TUint16*)(KHwBaseSdio3 + aOff) = v; }
static inline TUint8 Sd8(TUint aOff)              { return Reg8(KHwBaseSdio3 + aOff); }
static inline void SetSd8(TUint aOff, TUint8 v)   { SetReg8(KHwBaseSdio3 + aOff, v); }

class TSdCard
	{
public:
	TInt Init();
	TInt ReadBlock(TUint32 aLba, TUint32* aBuf);
	TInt ReadBlocks(TUint32 aLba, TInt aCount, TUint32* aBuf);
	TInt WriteBlock(TUint32 aLba, const TUint32* aBuf);
	TInt WriteBlocks(TUint32 aLba, TInt aCount, const TUint32* aBuf, TBool aPreErase);
	TBool CidAllowed() const;
private:
	TInt Fail(TInt aStep, TUint32 aStatus);
	TInt WaitInt(TUint32 aMask, TInt aStep);
	TInt Cmd(TUint aIndex, TUint32 aArg, TUint aFlags, TInt aStep);
	TInt ACmd(TUint aIndex, TUint32 aArg, TUint aFlags, TInt aStep);
	void SetClock(TUint32 aField);
public:
	TUint32 iSectors;
	TUint32 iHighCapacity;
	TUint16 iRca;
	TUint32 iErr;
	TUint32 iCid[4];		// SDHCI R2 layout: CID >> 8 (CRC dropped)
	TUint32 iBaseHz, iBusHz;	// controller base clock, data clock in use
	TBool iHighSpeed;
	TUint32 iSwitchStatus;
	TInt SwitchHighSpeed();
	};

TInt TSdCard::Fail(TInt aStep, TUint32 aStatus)
	{
	iErr = (aStep << 24) | (aStatus >> 16);
	SetSd32(ESdhcIntStatus, 0xFFFFFFFFu);
	SetSd8(ESdhcSoftReset, KResetCmd | KResetDat);
	return KErrGeneral;
	}

// ---- interrupt-driven waits (2026-11-17) ----
// In the SD DFC thread, a wait spins for up to KSpinUs, then enables the controller's interrupt signal for
// the awaited bits and sleeps on a fast semaphore. The ISR masks the signal (the INTC line is level) and
// queues an IDFC that signals the thread; a 100 ms timer wakes it too (a lost interrupt only costs time),
// and after 1 s the wait fails. Card set-up at boot (extension thread) stays polled. sd.irq=0: polled.
static TBool IrqWaits;
static NFastSemaphore IrqSem;
static TUint32 StSleeps, StTimeouts;
const TUint32 KSpinUs = 30;
static void IrqIdfcFn(TAny*)
	{
	NKern::FSSignal(&IrqSem);
	}
static TDfc* IrqIdfc;							// no queue: an IDFC (created at start-up)
static void IrqWakeTimerFn(TAny*)
	{
	++StTimeouts;
	NKern::FSSignal(&IrqSem);
	}
static NTimer* IrqWakeTimer;
static void SdIsr(TAny*)
	{
	SetSd32(ESdhcIntSignal, 0);					// line low; the thread looks at the status
	IrqIdfc->Add();
	}

TInt TSdCard::WaitInt(TUint32 aMask, TInt aStep)
	{
	if (IrqWaits && NKern::CurrentContext() == NKern::EThread)
		{
		const TUint32 t0 = TotoroPerfUs();
		for (;;)
			{
			TUint32 st = Sd32(ESdhcIntStatus);
			if (st & (KIntError | KIntErrMask))
				return Fail(aStep, st);
			if (st & aMask)
				{
				SetSd32(ESdhcIntStatus, st & aMask);
				return KErrNone;
				}
			const TUint32 el = TotoroPerfUs() - t0;
			if (el < KSpinUs)
				continue;
			if (el > 1000000)
				return Fail(aStep, 0xEEEE0000u);
			// sleep until the controller signals one of the awaited bits or an error
			SetSd32(ESdhcIntSignal, aMask | KIntError | KIntErrMask);
			st = Sd32(ESdhcIntStatus);
			if (st & (aMask | KIntError | KIntErrMask))
				{
				SetSd32(ESdhcIntSignal, 0);
				continue;
				}
			IrqSem.iOwningThread = NKern::CurrentThread();
			IrqWakeTimer->OneShot(NKern::TimerTicks(100));
			++StSleeps;
			NKern::FSWait(&IrqSem);
			IrqWakeTimer->Cancel();
			SetSd32(ESdhcIntSignal, 0);
			}
		}
	for (TInt i = 0; i < KSdSpinMax; i++)
		{
		TUint32 st = Sd32(ESdhcIntStatus);
		if (st & (KIntError | KIntErrMask))
			return Fail(aStep, st);
		if (st & aMask)
			{
			SetSd32(ESdhcIntStatus, st & aMask);
			return KErrNone;
			}
		}
	return Fail(aStep, 0xEEEE0000u);
	}

TInt TSdCard::Cmd(TUint aIndex, TUint32 aArg, TUint aFlags, TInt aStep)
	{
	TUint32 inhibit = KStateCmdInhibit | ((aFlags & KCmdData) ? KStateDatInhibit : 0);
	TInt i;
	for (i = 0; i < KSdSpinMax && (Sd32(ESdhcPresentState) & inhibit); i++)
		{}
	if (i == KSdSpinMax)
		return Fail(aStep, 0xDDDD0000u);
	SetSd32(ESdhcIntStatus, 0xFFFFFFFFu);
	SetSd32(ESdhcArgument, aArg);
	SetSd16(ESdhcCommand, (TUint16)(((aIndex & 0x3F) << 8) | (aFlags & 0xFF)));
	return WaitInt(KIntCmdComplete, aStep);
	}

TInt TSdCard::ACmd(TUint aIndex, TUint32 aArg, TUint aFlags, TInt aStep)
	{
	TInt r = Cmd(55, (TUint32)iRca << 16, KR1, aStep);
	return r ? r : Cmd(aIndex, aArg, aFlags, aStep);
	}

void TSdCard::SetClock(TUint32 aField)
	{
	SetSd16(ESdhcClockControl, 0);
	SetSd16(ESdhcClockControl, (TUint16)((aField << 8) | KClkIntEn));
	for (TInt i = 0; i < KSdSpinMax && !(Sd16(ESdhcClockControl) & KClkIntStable); i++)
		{}
	SetSd16(ESdhcClockControl, Sd16(ESdhcClockControl) | KClkSdEn);
	}

static TUint32 ClockField(TUint32 aBaseHz, TUint32 aTargetHz)
	{
	if (aTargetHz >= aBaseHz)
		return 0;
	for (TUint32 div = 1; div < 256; div <<= 1)
		if (aBaseHz / (2 * div) <= aTargetHz)
			return div;
	return 128;
	}

TInt TSdCard::Init()
	{
	iErr = 0;
	iRca = 0;
	// Cold-boot support (board_sysconfig SYSCFG_SDHC3): SD3 mux, CMD/DAT pull-ups, 6 mA drive
	SetReg32(KHwBaseSysCfg + 0x00, Reg32(KHwBaseSysCfg + 0x00) & ~0x3u);
	SetReg32(KHwBaseSysCfg + 0x0C,
			 (Reg32(KHwBaseSysCfg + 0x0C) & ~((3u << 19) | (3u << 22))) | (1u << 19) | (1u << 22));
	SetReg32(KHwBaseSysCfg + 0x20,
			 (Reg32(KHwBaseSysCfg + 0x20) & ~((7u << 6) | (7u << 9))) | (4u << 6) | (4u << 9));
	SetReg32(KHwBaseSysCfg + KHoSysCfgSdio3AhbClkEn, 1);
	SetReg32(KHwBaseClkPwr + KHoClkPwrSdio3Enable, 1);
	Kern::NanoWait(2000000);
	if (!(Sd32(ESdhcPresentState) & KStateCardInserted))
		return Fail(0x02, 0);

	// CMD/DAT reset only: a full reset would clear the power register
	SetSd8(ESdhcSoftReset, KResetCmd | KResetDat);
	for (TInt i = 0; i < KSdSpinMax && (Sd8(ESdhcSoftReset) & (KResetCmd | KResetDat)); i++)
		{}
	SetSd8(ESdhcPowerControl, 0x0F);			// 3.3 V, bus power (as Linux left it)
	SetSd8(ESdhcHostControl, 0);
	SetSd8(ESdhcTimeout, 0x0E);
	SetSd32(ESdhcIntSignal, 0);				// polled
	SetSd32(ESdhcIntEnable, 0x01FF00F7u);
	SetSd32(ESdhcIntStatus, 0xFFFFFFFFu);

	TUint32 baseHz = ((Sd32(ESdhcCapabilities) >> 8) & 0x3F) * 1000000u;
	if (!baseHz)
		baseHz = 50000000u;
	SetClock(ClockField(baseHz, 400000u));
	Kern::NanoWait(2000000);

	TInt r = Cmd(0, 0, KRspNone, 0x10);
	if (r) return r;
	Kern::NanoWait(2000000);
	if ((r = Cmd(8, 0x1AAu, KR7, 0x11)) != KErrNone) return r;
	if ((Sd32(ESdhcResp0) & 0xFFFu) != 0x1AAu) return Fail(0x12, 0);
	TUint32 ocr = 0;
	for (TInt t = 0; t < 1000; t++)
		{
		if ((r = ACmd(41, 0x40FF8000u, KR3, 0x13)) != KErrNone) return r;
		ocr = Sd32(ESdhcResp0);
		if (ocr & 0x80000000u) break;
		Kern::NanoWait(1000000);
		}
	if (!(ocr & 0x80000000u)) return Fail(0x14, 0);
	iHighCapacity = (ocr >> 30) & 1;
	if ((r = Cmd(2, 0, KR2, 0x15)) != KErrNone) return r;
	for (TInt i = 0; i < 4; i++)
		iCid[i] = Sd32(ESdhcResp0 + 4 * i);
	if ((r = Cmd(3, 0, KR6, 0x16)) != KErrNone) return r;
	iRca = (TUint16)(Sd32(ESdhcResp0) >> 16);
	if ((r = Cmd(9, (TUint32)iRca << 16, KR2, 0x17)) != KErrNone) return r;
	TUint32 csd[4] = { Sd32(ESdhcResp0), Sd32(ESdhcResp0 + 4), Sd32(ESdhcResp0 + 8), Sd32(ESdhcResp0 + 12) };
	if (((csd[3] >> 22) & 3) == 1)
		iSectors = (((csd[1] >> 8) & 0x3FFFFF) + 1) * 1024;	// CSD v2
	else
		{
		TUint32 bl = (csd[2] >> 8) & 0xF, cs = ((csd[2] & 3) << 10) | (csd[1] >> 22), m = (csd[1] >> 7) & 7;
		iSectors = ((cs + 1) << (m + 2)) << (bl > 9 ? bl - 9 : 0);
		}
	if ((r = Cmd(7, (TUint32)iRca << 16, KR1B, 0x18)) != KErrNone) return r;
	for (TInt i = 0; i < KSdSpinMax && (Sd32(ESdhcPresentState) & KStateDatInhibit); i++)
		{}
	SetSd32(ESdhcIntStatus, 0xFFFFFFFFu);
	if ((r = ACmd(6, 2, KR1, 0x1A)) != KErrNone) return r;		// 4-bit bus
	SetSd8(ESdhcHostControl, 1 << 1);
	// data clock: board config sd.mhz (default 25, the default-speed maximum every card supports;
	// was 13 MHz until 2026-11-17)
	TInt mhz = BoardConfigIntValue("sd.mhz", 25);
	if (mhz < 1 || mhz > 25)
		mhz = 25;
	TUint32 field = ClockField(baseHz, (TUint32)mhz * 1000000u);
	SetClock(field);
	iBaseHz = baseHz;
	iBusHz = field ? baseHz / (2 * field) : baseHz;
	iHighSpeed = EFalse;
	// high-speed mode (board config sd.hs, default 1): CMD6 switch, then the host's HS timing and a
	// clock up to 50 MHz (the controller divides by powers of two: 52 MHz base -> 26 MHz). Kept only if
	// the MBR still reads back with its signature; else back to default speed.
	if (BoardConfigIntValue("sd.hs", 1) && SwitchHighSpeed() == KErrNone)
		{
		SetSd8(ESdhcHostControl, Sd8(ESdhcHostControl) | (1 << 2));
		const TUint32 hsField = ClockField(baseHz, 50000000u);
		SetClock(hsField);
		TUint32 mbr[128];
		if (ReadBlock(0, mbr) == KErrNone && (mbr[127] >> 16) == 0xAA55)
			{
			iHighSpeed = ETrue;
			iBusHz = hsField ? baseHz / (2 * hsField) : baseHz;
			}
		else
			{
			SetSd8(ESdhcHostControl, Sd8(ESdhcHostControl) & ~(1 << 2));
			SetClock(field);
			}
		}
	return KErrNone;
	}

// CMD6 mode 1, function group 1 = 1 (high speed); the 64-byte status says which function is now set
TInt TSdCard::SwitchHighSpeed()
	{
	SetSd16(ESdhcBlockSize, 64);
	SetSd16(ESdhcBlockCount, 1);
	SetSd16(ESdhcTransferMode, (1 << 4) | (1 << 1));
	TInt r = Cmd(6, 0x80FFFFF1u, KR1 | KCmdData, 0x1B);
	if (r) return r;
	if ((r = WaitInt(KIntBufReadReady, 0x1C)) != KErrNone) return r;
	TUint32 st[16];
	for (TInt i = 0; i < 16; i++)
		st[i] = Sd32(ESdhcBuffer);
	if ((r = WaitInt(KIntXferComplete, 0x1D)) != KErrNone) return r;
	iSwitchStatus = st[4];			// bytes 16..19 (byte 16 low nibble: function group 1 result)
	return ((st[4] & 0xF) == 1) ? KErrNone : KErrNotSupported;
	}

// aCount (2..) blocks in one CMD18, the controller sending CMD12 at the end (auto CMD12)
TInt TSdCard::ReadBlocks(TUint32 aLba, TInt aCount, TUint32* aBuf)
	{
	if (aCount == 1)
		return ReadBlock(aLba, aBuf);
	SetSd16(ESdhcBlockSize, 512);
	SetSd16(ESdhcBlockCount, (TUint16)aCount);
	SetSd16(ESdhcTransferMode, (1 << 5) | (1 << 4) | (1 << 2) | (1 << 1));	// multi, read, auto CMD12, count
	TInt r = Cmd(18, iHighCapacity ? aLba : aLba * 512, KR1 | KCmdData, 0x24);
	if (r) return r;
	for (TInt b = 0; b < aCount; b++)
		{
		if ((r = WaitInt(KIntBufReadReady, 0x25)) != KErrNone) return r;
		for (TInt i = 0; i < 128; i++)
			*aBuf++ = Sd32(ESdhcBuffer);
		}
	return WaitInt(KIntXferComplete, 0x26);
	}

TInt TSdCard::ReadBlock(TUint32 aLba, TUint32* aBuf)
	{
	SetSd16(ESdhcBlockSize, 512);
	SetSd16(ESdhcBlockCount, 1);
	SetSd16(ESdhcTransferMode, (1 << 4) | (1 << 1));	// read, block count enable, no DMA
	TInt r = Cmd(17, iHighCapacity ? aLba : aLba * 512, KR1 | KCmdData, 0x20);
	if (r) return r;
	if ((r = WaitInt(KIntBufReadReady, 0x21)) != KErrNone) return r;
	for (TInt i = 0; i < 128; i++)
		aBuf[i] = Sd32(ESdhcBuffer);
	return WaitInt(KIntXferComplete, 0x22);
	}

TInt TSdCard::WriteBlock(TUint32 aLba, const TUint32* aBuf)
	{
	SetSd16(ESdhcBlockSize, 512);
	SetSd16(ESdhcBlockCount, 1);
	SetSd16(ESdhcTransferMode, (1 << 1));			// write, block count enable, no DMA
	TInt r = Cmd(24, iHighCapacity ? aLba : aLba * 512, KR1 | KCmdData, 0x30);
	if (r) return r;
	if ((r = WaitInt(KIntBufWriteReady, 0x31)) != KErrNone) return r;
	for (TInt i = 0; i < 128; i++)
		SetSd32(ESdhcBuffer, aBuf[i]);
	if ((r = WaitInt(KIntXferComplete, 0x32)) != KErrNone) return r;
	for (TInt i = 0; i < KSdSpinMax; i++)			// programming: DAT0 low = busy
		if (Sd32(ESdhcPresentState) & KStateDat0)
			return KErrNone;
	return Fail(0x33, 0);
	}

// aCount (2..) blocks in one CMD25, the controller sending CMD12 at the end (auto CMD12). With aPreErase,
// ACMD23 (SET_WR_BLK_ERASE_COUNT, mandatory for SD cards) first tells the card how many blocks follow, so it
// can erase them in one go. On an error the card may still be in receive-data state: CMD12 by hand, then
// wait for programming to end, keeping the first error in iErr.
TInt TSdCard::WriteBlocks(TUint32 aLba, TInt aCount, const TUint32* aBuf, TBool aPreErase)
	{
	if (aCount == 1)
		return WriteBlock(aLba, aBuf);
	TInt r = KErrNone;
	if (aPreErase && (r = ACmd(23, (TUint32)aCount, KR1, 0x34)) != KErrNone)
		return r;
	SetSd16(ESdhcBlockSize, 512);
	SetSd16(ESdhcBlockCount, (TUint16)aCount);
	SetSd16(ESdhcTransferMode, (1 << 5) | (1 << 2) | (1 << 1));	// multi, write, auto CMD12, count
	if ((r = Cmd(25, iHighCapacity ? aLba : aLba * 512, KR1 | KCmdData, 0x35)) == KErrNone)
		{
		for (TInt b = 0; b < aCount && r == KErrNone; b++)
			{
			if ((r = WaitInt(KIntBufWriteReady, 0x36)) != KErrNone)
				break;
			for (TInt i = 0; i < 128; i++)
				SetSd32(ESdhcBuffer, *aBuf++);
			}
		if (r == KErrNone)
			r = WaitInt(KIntXferComplete, 0x37);
		}
	if (r != KErrNone)
		{
		const TUint32 err = iErr;
		Cmd(12, 0, KR1B, 0x38);					// best effort: stop the transmission
		for (TInt i = 0; i < KSdSpinMax && !(Sd32(ESdhcPresentState) & KStateDat0); i++)
			{}
		SetSd32(ESdhcIntStatus, 0xFFFFFFFFu);
		iErr = err;
		return r;
		}
	for (TInt i = 0; i < KSdSpinMax; i++)			// programming: DAT0 low = busy
		if (Sd32(ESdhcPresentState) & KStateDat0)
			return KErrNone;
	return Fail(0x39, 0);
	}

static TInt HexNibble(char c)
	{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
	}

// The Linux CID string is 32 hex digits, most significant first, CRC byte last.
// SDHCI R2 keeps bits 127..8: resp[3] = digits 0..7 >> 8 ... i.e. drop the
// last two digits and right-align the remaining 30 in four words.
TBool TSdCard::CidAllowed() const
	{
	for (TInt n = 0; KWritableCids[n]; n++)
		{
		const char* h = KWritableCids[n];
		TUint32 w[4] = { 0, 0, 0, 0 };
		TBool ok = ETrue;
		for (TInt i = 0; i < 30 && ok; i++)		// digits 0..29 = CID bits 127..8
			{
			TInt v = HexNibble(h[i]);
			if (v < 0) { ok = EFalse; break; }
			TInt bit = (29 - i) * 4;			// position in the 120-bit value
			w[bit >> 5] |= (TUint32)v << (bit & 31);
			}
		if (ok && w[0] == iCid[0] && w[1] == iCid[1] && w[2] == iCid[2] && w[3] == iCid[3])
			return ETrue;
		}
	return EFalse;
	}

// ---- media drivers ------------------------------------------------------
//
// One SD card, two media, one DFC queue (so one thread owns the SDHCI):
//  - FAT: MBR partition p1 (types 0x0B/0x0C/0x06/0x0E) as local drive KSdLocalDrive
//    (EFixedMedia1); writable only for allowlisted cards;
//  - ROFS: MBR partition of type 0xDA holding qembian's SYBROFS image (romcompose.py
//    --rofs-drives: 4 KB header "SYBROFS\0", size, version 2, count, {drive, offset, size}...,
//    data from +0x1000), served read-only on the drives the header names (EFixedMedia2,
//    KPartitionTypeRofs), as qembian's medrofs stand-in serves it from QEMU's flash window.

//  - USER (C:, E7): a fixed 256 MiB region inside the 0xDA partition, 128 MiB after its start
//    (the SYBROFS data ends below that), as local drive KSdUserDrive (EFixedMedia3); writable
//    only for allowlisted cards, every write bounded to the region. EStart formats it on the
//    first boot (FS_FORMAT_CORRUPT); after that the phone's C: persists.

const TUint8 KPartTypeRofsRaw = 0xDA;
const TInt KMaxRofs = 4;
const TInt KSdUserDrive = 2;
const TUint32 KUserOffsetSectors = 0x40000;		// 128 MiB into the 0xDA partition
const TUint32 KUserSectors = 0x80000;			// 256 MiB

static TSdCard TheCard;
static TBool CardOk;
static TBool CardWritable;
static TUint32 FatLba, FatSectors, FatType;
static TUint32 RofsLba;							// first sector of the SYBROFS image (header page)
static TUint32 RofsSectors;						// the 0xDA partition's length
static TUint32 UserLba, UserSectors;			// C: region (0: none)
static TInt UserMediaId = -1;
static TInt UserDriveNumbers[1] = { KSdUserDrive };
static TInt RofsCount;
static TInt RofsDrives[KMaxRofs];
static TInt RofsOffset[KMaxRofs], RofsLen[KMaxRofs];
static TInt RofsSize;							// bytes of image data after the header page
static TInt FatMediaId = -1, RofsMediaId = -1;
static TUint32 Sector[128];

static inline TUint32 Le32(const TUint8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }

// read statistics, printed every 10 s: requests, blocks, multi-block commands, time in card I/O
static TUint32 StReq, StBlocks, StMulti, StIoUs, StLastUs;
static TUint32 StHits, StMisses;					// ROFS cache
static TUint32 StWReq, StWBlocks, StWMulti, StWUs;	// writes (C: and FAT), programming wait included
static TBool MultiBlock = ETrue;					// board config sd.multi=0: one CMD17 per block
static TBool MultiWrite = ETrue;					// board config sd.mwrite=0: one CMD24 per block
static TBool PreErase = ETrue;						// board config sd.preerase=0: no ACMD23 before CMD25
const TInt KMultiMax = 32;							// blocks per CMD18 (16 KB)
static TUint32 BigBuf[128 * KMultiMax];

static void SdStats()
	{
	const TUint32 now = TotoroPerfUs();
	if (now - StLastUs < 30000000)		// every 30 s (8 KB log ring)
		return;
	if (StReq || StWReq)
		Kern::Printf("totoro SD: in %d ms: %d reads, %d blocks (%d multi-block commands), %d ms, %d us/block; "
					 "%d writes, %d blocks (%d multi-block), %d ms, %d us/block; ROFS cache %d hits %d misses; %d sleeps, %d timer wakes; bus %d MHz%s",
					 (now - StLastUs) / 1000, StReq, StBlocks, StMulti, StIoUs / 1000, StBlocks ? StIoUs / StBlocks : 0,
					 StWReq, StWBlocks, StWMulti, StWUs / 1000, StWBlocks ? StWUs / StWBlocks : 0, StHits, StMisses, StSleeps, StTimeouts, TheCard.iBusHz / 1000000,
					 TheCard.iHighSpeed ? " (high speed)" : "");
	StReq = StBlocks = StMulti = StIoUs = 0;
	StWReq = StWBlocks = StWMulti = StWUs = 0;
	StHits = StMisses = 0;
	StSleeps = StTimeouts = 0;
	StLastUs = now;
	}

// Read aLen bytes at byte offset aPos of the card into the request's client buffer.
static TInt ReadToClient(TLocDrvRequest& m, Int64 aPos, Int64 aLen, TUint32& aCounter)
	{
	TInt done = 0;
	++StReq;
	while (aLen > 0)
		{
		TUint32 lba = (TUint32)(aPos >> 9);
		TInt off = (TInt)(aPos & 511);
		if (MultiBlock && !off && aLen >= 1024)
			{
			// whole blocks: up to KMultiMax in one command
			TInt nb = (TInt)Min(aLen >> 9, (Int64)KMultiMax);
			const TUint32 t0 = TotoroPerfUs();
			if (TheCard.ReadBlocks(lba, nb, BigBuf) != KErrNone)
				{
				Kern::Printf("totoro SD: read LBA %d x%d failed %08x", lba, nb, TheCard.iErr);
				return KErrCorrupt;
				}
			StIoUs += TotoroPerfUs() - t0;
			StBlocks += nb;
			++StMulti;
			TPtrC8 des((const TUint8*)BigBuf, nb * 512);
			TInt r = m.WriteRemote(&des, done);
			if (r != KErrNone)
				return r;
			done += nb * 512;
			aPos += nb * 512;
			aLen -= nb * 512;
			aCounter += nb;
			VarCrumb(48, aCounter);	// breadcrumb word 48: SD block reads
			continue;
			}
		TInt n = 512 - off;
		if (n > aLen) n = (TInt)aLen;
		const TUint32 t0 = TotoroPerfUs();
		if (TheCard.ReadBlock(lba, Sector) != KErrNone)
			{
			Kern::Printf("totoro SD: read LBA %d failed %08x", lba, TheCard.iErr);
			return KErrCorrupt;
			}
		StIoUs += TotoroPerfUs() - t0;
		++StBlocks;
		TPtrC8 des((const TUint8*)Sector + off, n);
		TInt r = m.WriteRemote(&des, done);
		if (r != KErrNone)
			return r;
		done += n;
		aPos += n;
		aLen -= n;
		VarCrumb(48, ++aCounter);	// breadcrumb word 48: SD block reads
		}
	SdStats();
	return KErrCompletion;
	}

static TUint32 Reads, Writes;

class DPhysicalDeviceMediaSd : public DPhysicalDevice
	{
public:
	DPhysicalDeviceMediaSd();
	virtual TInt Install();
	virtual void GetCaps(TDes8& aDes) const;
	virtual TInt Create(DBase*& aChannel, TInt aMediaId, const TDesC8* anInfo, const TVersion& aVer);
	virtual TInt Validate(TInt aDeviceType, const TDesC8* anInfo, const TVersion& aVer);
	virtual TInt Info(TInt aFunction, TAny* a1);
	};

class DMediaDriverSdFat : public DMediaDriver
	{
public:
	DMediaDriverSdFat(TInt aMediaId) : DMediaDriver(aMediaId) {}
	virtual TInt Request(TLocDrvRequest& aRequest);
	virtual void Disconnect(DLocalDrive* aLocalDrive, TThreadMessage* aMsg) { DMediaDriver::Disconnect(aLocalDrive, aMsg); }
	virtual TInt PartitionInfo(TPartitionInfo& anInfo);
	virtual void NotifyPowerDown() {}
	virtual void NotifyEmergencyPowerDown() {}
private:
	TInt Caps(TLocDrvRequest& m);
	TInt Write(TLocDrvRequest& m);
	};

class DMediaDriverSdRofs : public DMediaDriver
	{
public:
	DMediaDriverSdRofs(TInt aMediaId) : DMediaDriver(aMediaId) {}
	virtual TInt Request(TLocDrvRequest& aRequest);
	virtual void Disconnect(DLocalDrive* aLocalDrive, TThreadMessage* aMsg) { DMediaDriver::Disconnect(aLocalDrive, aMsg); }
	virtual TInt PartitionInfo(TPartitionInfo& anInfo);
	virtual void NotifyPowerDown() {}
	virtual void NotifyEmergencyPowerDown() {}
	};

class DMediaDriverSdUser : public DMediaDriver
	{
public:
	DMediaDriverSdUser(TInt aMediaId) : DMediaDriver(aMediaId) {}
	virtual TInt Request(TLocDrvRequest& aRequest);
	virtual void Disconnect(DLocalDrive* aLocalDrive, TThreadMessage* aMsg) { DMediaDriver::Disconnect(aLocalDrive, aMsg); }
	virtual TInt PartitionInfo(TPartitionInfo& anInfo);
	virtual void NotifyPowerDown() {}
	virtual void NotifyEmergencyPowerDown() {}
	};

DPhysicalDeviceMediaSd::DPhysicalDeviceMediaSd()
	{
	iUnitsMask = 0x1;
	iVersion = TVersion(KMediaDriverInterfaceMajorVersion, KMediaDriverInterfaceMinorVersion, KMediaDriverInterfaceBuildVersion);
	}

TInt DPhysicalDeviceMediaSd::Install()			{ return SetName(&KPddName); }
void DPhysicalDeviceMediaSd::GetCaps(TDes8&) const	{}
TInt DPhysicalDeviceMediaSd::Info(TInt aFunction, TAny*)
	{
	return aFunction == EPriority ? KMediaDriverPriorityNormal : KErrNotSupported;
	}

TInt DPhysicalDeviceMediaSd::Validate(TInt aDeviceType, const TDesC8*, const TVersion& aVer)
	{
	if (!Kern::QueryVersionSupported(iVersion, aVer))
		return KErrNotSupported;
	if (aDeviceType == EFixedMedia1 && FatSectors)
		return KErrNone;
	if (aDeviceType == EFixedMedia2 && RofsCount)
		return KErrNone;
	if (aDeviceType == EFixedMedia3 && UserSectors)
		return KErrNone;
	return KErrNotSupported;
	}

TInt DPhysicalDeviceMediaSd::Create(DBase*& aChannel, TInt aMediaId, const TDesC8*, const TVersion& aVer)
	{
	if (!Kern::QueryVersionSupported(iVersion, aVer) || !CardOk)
		return KErrNotSupported;
	DMediaDriver* d = NULL;
	if (aMediaId == FatMediaId)
		{
		d = new DMediaDriverSdFat(aMediaId);
		if (d) d->SetTotalSizeInBytes((Int64)TheCard.iSectors * 512);
		}
	else if (aMediaId == RofsMediaId)
		{
		d = new DMediaDriverSdRofs(aMediaId);
		if (d) d->SetTotalSizeInBytes(RofsSize);
		}
	else if (aMediaId == UserMediaId)
		{
		d = new DMediaDriverSdUser(aMediaId);
		if (d) d->SetTotalSizeInBytes((Int64)UserSectors * 512);
		}
	else
		return KErrNotSupported;
	aChannel = d;
	if (!d)
		return KErrNoMemory;
	d->OpenMediaDriverComplete(KErrNone);
	return KErrNone;
	}

// ---- FAT medium ----

TInt DMediaDriverSdFat::PartitionInfo(TPartitionInfo& anInfo)
	{
	anInfo.iMediaSizeInBytes = TotalSizeInBytes();
	anInfo.iPartitionCount = 1;
	anInfo.iEntry[0].iPartitionBaseAddr = (Int64)FatLba * 512;
	anInfo.iEntry[0].iPartitionLen = (Int64)FatSectors * 512;
	anInfo.iEntry[0].iPartitionType = FatType;
	return KErrCompletion;
	}

TInt DMediaDriverSdFat::Caps(TLocDrvRequest& m)
	{
	TLocalDriveCapsV6& caps = *(TLocalDriveCapsV6*)m.RemoteDes();
	caps.iType = EMediaHardDisk;
	caps.iConnectionBusType = EConnectionBusInternal;
	caps.iDriveAtt = KDriveAttLocal | KDriveAttRemovable;
	caps.iMediaAtt = CardWritable ? 0 : KMediaAttWriteProtected;	// only allowlisted cards are writable
	caps.iFileSystemId = KDriveFileSysFAT;
	caps.iPartitionType = (TUint16)FatType;
	caps.iSize = m.Drive()->iPartitionLen;
	caps.iHiddenSectors = FatLba;
	caps.iEraseBlockSize = 512;
	caps.iBlockSize = 512;
	caps.iSectorSizeInBytes = 512;
	caps.iNumberOfSectors = (TUint32)(m.Drive()->iPartitionLen >> 9);
	caps.iMaxBytesPerFormat = 0;
	SetTotalSizeInBytes(caps);
	return KErrCompletion;
	}

// Write the request's data at byte aPos of the card, never outside sectors
// [aFirst, aFirst + aCount) (the medium's own area).
static TInt WriteFromClient(TLocDrvRequest& m, Int64 pos, Int64 len, TUint32 aFirst, TUint32 aCount)
	{
	if (!CardWritable)
		return KErrAccessDenied;
	if (pos < (Int64)aFirst * 512 || len < 0 || pos + len > ((Int64)aFirst + aCount) * 512)
		return KErrArgument;
	TInt done = 0;
	++StWReq;
	const TUint32 tw = TotoroPerfUs();
	while (len > 0)
		{
		TUint32 lba = (TUint32)(pos >> 9);
		TInt off = (TInt)(pos & 511);
		if (MultiWrite && !off && len >= 1024)
			{
			// whole blocks: up to KMultiMax in one CMD25 (still inside [aFirst, aFirst + aCount), checked above)
			TInt nb = (TInt)Min(len >> 9, (Int64)KMultiMax);
			TPtr8 des((TUint8*)BigBuf, nb * 512, nb * 512);
			TInt r = m.ReadRemote(&des, done);
			if (r != KErrNone)
				return r;
			if (TheCard.WriteBlocks(lba, nb, BigBuf, PreErase) != KErrNone)
				{
				Kern::Printf("totoro SD: write LBA %d x%d failed %08x", lba, nb, TheCard.iErr);
				return KErrCorrupt;
				}
			StWBlocks += nb;
			++StWMulti;
			done += nb * 512;
			pos += nb * 512;
			len -= nb * 512;
			Writes += nb;
			VarCrumb(50, Writes);	// breadcrumb word 50: SD block writes
			continue;
			}
		TInt n = 512 - off;
		if (n > len) n = (TInt)len;
		++StWBlocks;
		if (n != 512 && TheCard.ReadBlock(lba, Sector) != KErrNone)	// read-modify-write
			return KErrCorrupt;
		TPtr8 des((TUint8*)Sector + off, n, n);
		TInt r = m.ReadRemote(&des, done);
		if (r != KErrNone)
			return r;
		if (TheCard.WriteBlock(lba, Sector) != KErrNone)
			{
			Kern::Printf("totoro SD: write LBA %d failed %08x", lba, TheCard.iErr);
			return KErrCorrupt;
			}
		done += n;
		pos += n;
		len -= n;
		VarCrumb(50, ++Writes);	// breadcrumb word 50: SD block writes
		}
	StWUs += TotoroPerfUs() - tw;
	SdStats();
	return KErrCompletion;
	}

TInt DMediaDriverSdFat::Write(TLocDrvRequest& m)
	{
	Int64 pos = m.Pos(), len = m.Length();
	if (pos < 0 || len < 0 || pos + len > TotalSizeInBytes())
		return KErrArgument;
	return WriteFromClient(m, pos, len, FatLba, FatSectors);		// never outside p1
	}

// ---- USER medium (C:; positions are relative to the region) ----

TInt DMediaDriverSdUser::PartitionInfo(TPartitionInfo& anInfo)
	{
	anInfo.iMediaSizeInBytes = (Int64)UserSectors * 512;
	anInfo.iPartitionCount = 1;
	anInfo.iEntry[0].iPartitionBaseAddr = 0;
	anInfo.iEntry[0].iPartitionLen = (Int64)UserSectors * 512;
	anInfo.iEntry[0].iPartitionType = KPartitionTypeFAT16;
	return KErrCompletion;
	}

TInt DMediaDriverSdUser::Request(TLocDrvRequest& m)
	{
	const Int64 size = (Int64)UserSectors * 512;
	Int64 pos = m.Pos(), len = m.Length();
	switch (m.Id())
		{
		case DLocalDrive::ECaps:
			{
			TLocalDriveCapsV6& caps = *(TLocalDriveCapsV6*)m.RemoteDes();
			caps.iType = EMediaHardDisk;
			caps.iConnectionBusType = EConnectionBusInternal;
			caps.iDriveAtt = KDriveAttLocal | KDriveAttInternal;
			caps.iMediaAtt = CardWritable ? KMediaAttFormattable : KMediaAttWriteProtected;
			caps.iFileSystemId = KDriveFileSysFAT;
			caps.iPartitionType = KPartitionTypeFAT16;
			caps.iSize = m.Drive()->iPartitionLen;
			caps.iHiddenSectors = 0;
			caps.iEraseBlockSize = 512;
			caps.iBlockSize = 512;
			caps.iSectorSizeInBytes = 512;
			caps.iNumberOfSectors = UserSectors;
			caps.iMaxBytesPerFormat = 0x10000;
			SetTotalSizeInBytes(caps);
			return KErrCompletion;
			}
		case DLocalDrive::ERead:
			if (pos < 0 || len < 0 || pos + len > size)
				return KErrArgument;
			return ReadToClient(m, (Int64)UserLba * 512 + pos, len, Reads);
		case DLocalDrive::EWrite:
			if (pos < 0 || len < 0 || pos + len > size)
				return KErrArgument;
			return WriteFromClient(m, (Int64)UserLba * 512 + pos, len, UserLba, UserSectors);
		case DLocalDrive::EFormat:
			// the FAT file system writes its own boot sector, FATs and root directory:
			// a format chunk needs no erase (local media bounds the chunks to the region)
			if (!CardWritable)
				return KErrAccessDenied;
			return (pos < 0 || len < 0 || pos + len > size) ? KErrArgument : KErrCompletion;
		case DLocalDrive::EEnlarge:
		case DLocalDrive::EReduce:
			return KErrNotSupported;
		default:
			return KErrNotSupported;
		}
	}

TInt DMediaDriverSdFat::Request(TLocDrvRequest& m)
	{
	switch (m.Id())
		{
		case DLocalDrive::ECaps:
			return Caps(m);
		case DLocalDrive::ERead:
			{
			Int64 pos = m.Pos(), len = m.Length();
			if (pos < 0 || len < 0 || pos + len > TotalSizeInBytes())
				return KErrArgument;
			return ReadToClient(m, pos, len, Reads);
			}
		case DLocalDrive::EWrite:
			return Write(m);
		case DLocalDrive::EFormat:
		case DLocalDrive::EEnlarge:
		case DLocalDrive::EReduce:
			return KErrAccessDenied;			// never: cards come formatted
		default:
			return KErrNotSupported;
		}
	}

// ---- ROFS read-ahead cache (2026-11-17) ----
// Each SD read command costs the card ~1.5 ms before data flows; ROFS requests average under 3 blocks.
// ROFS is read-only, so it is read in 16 KB chunks (one CMD18 each) kept in an LRU cache.
// Size: board config sd.rofscache = 0 off, 1 the default, otherwise KB (rounded down to whole
// chunks, at most KMaxCacheChunks). The phone has 296 MB, the 5800 user side expects 128 MB.
const TInt KChunkBlocks = KMultiMax, KChunkBytes = KChunkBlocks * 512;
const TInt KDefaultCacheKb = 4096;					// 4 MB (was 256 KB)
const TInt KMinCacheChunks = 16;					// 256 KB: the allocation falls back to this
const TInt KMaxCacheChunks = 512;					// 8 MB
static TInt CacheChunks;
static TUint8* CacheMem;
static TUint32 CacheLba[KMaxCacheChunks];			// first LBA of each cached chunk; 0 = empty
static TUint32 CacheAge[KMaxCacheChunks], CacheClock;
static TBool RofsCache = ETrue;					// board config sd.rofscache=0: off

static TUint8* CacheChunk(TUint32 aLba)
	{
	TInt slot = -1, oldest = 0;
	for (TInt i = 0; i < CacheChunks; i++)
		{
		if (CacheLba[i] == aLba)
			{
			slot = i;
			break;
			}
		if (CacheAge[i] < CacheAge[oldest])
			oldest = i;
		}
	if (slot >= 0)
		{
		++StHits;
		CacheAge[slot] = ++CacheClock;
		return CacheMem + slot * KChunkBytes;
		}
	++StMisses;
	// never past the 0xDA partition's end (the chunk is aligned to the image data start)
	TInt nb = KChunkBlocks;
	if (aLba + nb > RofsLba + RofsSectors)
		nb = (TInt)(RofsLba + RofsSectors - aLba);
	TUint8* buf = CacheMem + oldest * KChunkBytes;
	CacheLba[oldest] = 0;
	const TUint32 t0 = TotoroPerfUs();
	if (nb <= 0 || TheCard.ReadBlocks(aLba, nb, (TUint32*)buf) != KErrNone)
		{
		Kern::Printf("totoro SD: ROFS chunk LBA %d x%d failed %08x", aLba, nb, TheCard.iErr);
		return NULL;
		}
	StIoUs += TotoroPerfUs() - t0;
	StBlocks += nb;
	++StMulti;
	CacheLba[oldest] = aLba;
	CacheAge[oldest] = ++CacheClock;
	return buf;
	}

// aLen bytes at byte offset aPos of the card (inside the ROFS image) through the cache
static TInt ReadRofsCached(TLocDrvRequest& m, Int64 aPos, Int64 aLen)
	{
	const Int64 base = (Int64)RofsLba * 512 + 0x1000;		// chunks are aligned to the image data
	TInt done = 0;
	++StReq;
	while (aLen > 0)
		{
		const Int64 rel = aPos - base;
		const Int64 chunkStart = rel - rel % KChunkBytes;
		const TInt off = (TInt)(rel - chunkStart);
		TInt n = KChunkBytes - off;
		if (n > aLen) n = (TInt)aLen;
		TUint8* c = CacheChunk((TUint32)((base + chunkStart) >> 9));
		if (!c)
			return KErrCorrupt;
		TPtrC8 des(c + off, n);
		TInt r = m.WriteRemote(&des, done);
		if (r != KErrNone)
			return r;
		done += n;
		aPos += n;
		aLen -= n;
		}
	SdStats();
	return KErrCompletion;
	}

// ---- ROFS medium (positions are relative to the image data, after the header page) ----

TInt DMediaDriverSdRofs::PartitionInfo(TPartitionInfo& anInfo)
	{
	anInfo.iMediaSizeInBytes = RofsSize;
	anInfo.iPartitionCount = RofsCount;
	for (TInt i = 0; i < RofsCount; ++i)
		{
		anInfo.iEntry[i].iPartitionBaseAddr = RofsOffset[i];
		anInfo.iEntry[i].iPartitionLen = RofsLen[i];
		anInfo.iEntry[i].iPartitionType = KPartitionTypeRofs;
		}
	return KErrCompletion;
	}

TInt DMediaDriverSdRofs::Request(TLocDrvRequest& m)
	{
	switch (m.Id())
		{
		case DLocalDrive::ECaps:
			{
			TLocalDriveCapsV6& caps = *(TLocalDriveCapsV6*)m.RemoteDes();
			caps.iType = EMediaNANDFlash;
			caps.iConnectionBusType = EConnectionBusInternal;
			caps.iDriveAtt = KDriveAttLocal | KDriveAttInternal;
			caps.iMediaAtt = KMediaAttWriteProtected;
			caps.iFileSystemId = KDriveFileSysROFS;
			caps.iPartitionType = KPartitionTypeRofs;
			caps.iSize = m.Drive()->iPartitionLen;
			caps.iHiddenSectors = 0;
			caps.iEraseBlockSize = 0x20000;
			caps.iBlockSize = 512;
			SetTotalSizeInBytes(caps);
			return KErrCompletion;
			}
		case DLocalDrive::ERead:
			{
			Int64 pos = m.Pos(), len = m.Length();
			if (pos < 0 || len < 0 || pos + len > RofsSize)
				return KErrArgument;
			if (CacheMem)
				return ReadRofsCached(m, (Int64)RofsLba * 512 + 0x1000 + pos, len);
			return ReadToClient(m, (Int64)RofsLba * 512 + 0x1000 + pos, len, Reads);
			}
		case DLocalDrive::EWrite:
		case DLocalDrive::EFormat:
		case DLocalDrive::EEnlarge:
		case DLocalDrive::EReduce:
			return KErrAccessDenied;
		default:
			return KErrNotSupported;
		}
	}

// ---- start-up: find the partitions, register the media ----

static void ProbeCard()
	{
	CardOk = (TheCard.Init() == KErrNone);
	if (!CardOk)
		{
		Kern::Printf("totoro SD: init failed, step/status %08x", TheCard.iErr);
		VarCrumb(49, 0xE0000000u | TheCard.iErr);	// breadcrumb word 49: SD init error
		return;
		}
	CardWritable = TheCard.CidAllowed();
	MultiBlock = BoardConfigIntValue("sd.multi", 1) != 0;
	MultiWrite = BoardConfigIntValue("sd.mwrite", 1) != 0;
	PreErase = BoardConfigIntValue("sd.preerase", 1) != 0;
	Kern::Printf("totoro SD: base clock %d Hz, bus %d Hz%s (switch status %08x), multi-block reads %s, writes %s%s",
				 TheCard.iBaseHz, TheCard.iBusHz, TheCard.iHighSpeed ? " high speed" : "", TheCard.iSwitchStatus,
				 MultiBlock ? "on" : "off", MultiWrite ? "on" : "off", MultiWrite && PreErase ? " (pre-erase)" : "");
	Kern::Printf("totoro SD: CID %08x%08x%08x%08x, %d sectors (%s), %s", TheCard.iCid[3], TheCard.iCid[2],
		TheCard.iCid[1], TheCard.iCid[0], TheCard.iSectors, TheCard.iHighCapacity ? "SDHC" : "SDSC",
		CardWritable ? "WRITABLE (allowlisted card)" : "READ-ONLY");
	if (TheCard.ReadBlock(0, Sector) != KErrNone)
		return;
	const TUint8* s = (const TUint8*)Sector;
	if (s[510] != 0x55 || s[511] != 0xAA)
		return;
	for (TInt i = 0; i < 4; i++)
		{
		const TUint8* e = s + 446 + 16 * i;
		TUint8 t = e[4];
		TUint32 lba = Le32(e + 8), n = Le32(e + 12);
		if (!t || !lba || !n)
			continue;
		if (!FatSectors && (t == 0x0B || t == 0x0C || t == 0x06 || t == 0x0E))
			{ FatType = t; FatLba = lba; FatSectors = n; }
		else if (!RofsLba && t == KPartTypeRofsRaw)
			{ RofsLba = lba; RofsSectors = n; }
		}
	Kern::Printf("totoro SD: FAT partition type %02x at LBA %d, %d sectors", FatType, FatLba, FatSectors);
	if (!RofsLba || TheCard.ReadBlock(RofsLba, Sector) != KErrNone)
		return;
	const TUint32* h = Sector;
	if (h[0] != 0x52425953 /*"SYBR"*/ || h[1] != 0x0053464f /*"OFS\0"*/ || h[3] != 2 || h[4] < 1 || h[4] > (TUint32)KMaxRofs)
		{
		Kern::Printf("totoro SD: partition 0xDA at LBA %d has no SYBROFS v2 header", RofsLba);
		return;
		}
	RofsSize = (TInt)h[2];
	for (TInt i = 0; i < (TInt)h[4]; ++i)
		{
		RofsDrives[i] = (TInt)h[5 + 3 * i];
		RofsOffset[i] = (TInt)h[6 + 3 * i];
		RofsLen[i] = (TInt)h[7 + 3 * i];
		if (RofsOffset[i] < 0 || RofsLen[i] <= 0 || RofsOffset[i] + RofsLen[i] > RofsSize)
			{
			Kern::Printf("totoro SD: SYBROFS entry %d out of range", i);
			return;
			}
		}
	RofsCount = (TInt)h[4];
	Kern::Printf("totoro SD: SYBROFS at LBA %d: %d bytes, %d image(s), drives %d..%d",
		RofsLba, RofsSize, RofsCount, RofsDrives[0], RofsDrives[RofsCount - 1]);
	// C: region: only on a writable card, after the ROFS data, inside the partition
	if (CardWritable && (TUint32)(RofsSize + 0x1000 + 511) / 512 <= KUserOffsetSectors &&
		RofsSectors >= KUserOffsetSectors + KUserSectors)
		{
		UserLba = RofsLba + KUserOffsetSectors;
		UserSectors = KUserSectors;
		Kern::Printf("totoro SD: C: region at LBA %d, %d sectors (local drive %d)", UserLba, UserSectors, KSdUserDrive);
		}
	else
		Kern::Printf("totoro SD: no C: region (writable %d, ROFS %d bytes, partition %d sectors)",
			CardWritable, RofsSize, RofsSectors);
	}

DECLARE_EXTENSION_PDD()
	{
	return new DPhysicalDeviceMediaSd;
	}

DECLARE_STANDARD_EXTENSION()
	{
	ProbeCard();
	if (!CardOk)
		return KErrNone;		// no card: don't fail the boot
	TDynamicDfcQue* q;
	TInt r = Kern::DynamicDfcQCreate(q, 24, KSdDriveName);
	if (r != KErrNone)
		return r;
	if (FatSectors)
		{
		DPrimaryMediaBase* pM = new DPrimaryMediaBase;
		if (!pM)
			return KErrNoMemory;
		pM->iDfcQ = q;
		r = LocDrv::RegisterMediaDevice(EFixedMedia1, 1, &SdDriveNumbers[0], pM, 1, KSdDriveName);
		FatMediaId = pM->iMediaId;
		pM->iMsgQ.Receive();
		Kern::Printf("totoro SD: FAT media on local drive %d (%d)", KSdLocalDrive, r);
		}
	if (RofsCount)
		{
		TInt kb = BoardConfigIntValue("sd.rofscache", 1);
		RofsCache = kb != 0 && MultiBlock;
		if (kb == 1)
			kb = KDefaultCacheKb;
		TInt chunks = kb / (KChunkBytes / 1024);
		if (chunks > KMaxCacheChunks)
			chunks = KMaxCacheChunks;
		if (chunks < KMinCacheChunks)
			chunks = KMinCacheChunks;
		if (RofsCache)
			{
			// halve down to the old 256 KB if the kernel heap cannot grow that far
			NKern::ThreadEnterCS();
			for (; !CacheMem && chunks >= KMinCacheChunks; chunks >>= 1)
				if ((CacheMem = (TUint8*)Kern::Alloc(chunks * KChunkBytes)) != NULL)
					CacheChunks = chunks;
			NKern::ThreadLeaveCS();
			}
		Kern::Printf("totoro SD: ROFS cache %d KB %s", CacheChunks * KChunkBytes / 1024, CacheMem ? "on" : "off");
		DPrimaryMediaBase* pR = new DPrimaryMediaBase;
		if (!pR)
			return KErrNoMemory;
		pR->iDfcQ = q;				// same queue: one thread owns the SDHCI
		_LIT(KRofsName, "SDRofs");
		r = LocDrv::RegisterMediaDevice(EFixedMedia2, RofsCount, &RofsDrives[0], pR, 1, KRofsName);
		RofsMediaId = pR->iMediaId;
		pR->iMsgQ.Receive();
		Kern::Printf("totoro SD: ROFS media on local drives %d..%d (%d)", RofsDrives[0], RofsDrives[RofsCount - 1], r);
		}
	if (UserSectors)
		{
		DPrimaryMediaBase* pU = new DPrimaryMediaBase;
		if (!pU)
			return KErrNoMemory;
		pU->iDfcQ = q;				// same queue: one thread owns the SDHCI
		_LIT(KUserName, "SDUser");
		r = LocDrv::RegisterMediaDevice(EFixedMedia3, 1, &UserDriveNumbers[0], pU, 1, KUserName);
		UserMediaId = pU->iMediaId;
		pU->iMsgQ.Receive();
		Kern::Printf("totoro SD: C: media on local drive %d (%d)", KSdUserDrive, r);
		}
	if (BoardConfigIntValue("sd.irq", 1))
		{
		SetSd32(ESdhcIntSignal, 0);
		NKern::ThreadEnterCS();
		IrqIdfc = new TDfc(IrqIdfcFn, NULL);
		IrqWakeTimer = new NTimer(IrqWakeTimerFn, NULL);
		NKern::ThreadLeaveCS();
		r = (IrqIdfc && IrqWakeTimer) ? Interrupt::Bind(EIntSdio3, SdIsr, NULL) : KErrNoMemory;
		if (r == KErrNone)
			r = Interrupt::Enable(EIntSdio3);
		IrqWaits = (r == KErrNone);
		Kern::Printf("totoro SD: interrupt-driven waits %s (%d)", IrqWaits ? "on" : "off", r);
		}
	return KErrNone;
	}
