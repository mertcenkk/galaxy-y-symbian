// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): BCM4330 Wi-Fi, phase 1 probe over SDIO1.
//
// Powers the BCM4330's WLAN core, brings up SDIO1 (the same Arasan SDHCI 2.0 core as SDIO3, polled PIO),
// runs SDIO card init (CMD0, CMD5, CMD3, CMD7), reads the CCCR and the CIS manufacturer tuple, enables
// function 1, requests the backplane ALP clock and reads the chipcommon chip ID at 0x18000000 with one
// CMD53. No firmware, nothing for Symbian yet: docs/drivers/audio-wifi-modem.md (Wi-Fi) has the plan.
//
// Board facts (Linux arch/arm/mach-bcm215xx/board-totoro.c bcm_wlan_power_on / board_sysconfig(SDHC1),
// clock-21553.c, reg_syscfg.h; drivers/net/wireless/bcmdhd sbsdio.h / sdio.h):
//   - power: GPIO 21 (BT_VREG, the chip's shared regulator; totoro_bt.cpp keeps it on) high and 50 ms if it
//     was low, then GPIO 24 (WL_REG_ON) high and 150 ms. IOCR6 bit 19 (GPIO25_24_MUX) clear: GPIO 24 is a GPIO.
//   - SDIO1 0x08110000 (IRQ 27, unused here): SYSCFG +0x138 AHB clock, CLKPWR +0x30 enable, +0x34 divider
//     (0: 104 / 2 = 52 MHz). Pins: IOCR0 SD1_MUX (bits 3-4) = 0, IOCR0 bit 12 (GPIO52_GPEN7_MUX) set,
//     IOCR2 SD1 CMD/DAT pulls (bits 24-27) = up, GPIO 37 (WLAN_CLK_REQ) input.
//   - backplane: F1 0x1000A..C address window (b15, b23:16, b31:24), F1 0x1000E ChipClockCSR (0x28 =
//     force HW clkreq off | ALP request; 0x40 = ALP available), 32-bit access = offset | 0x8000.
// Runs once, wifi.delay_s after Init3 (default 25: after the Bluetooth bring-up), on its own DFC thread.
// Results: "totoro WF:" log lines and, on the reboot chord, "WF R" lines (TotoroWifiReport).
// Board config: wifi.enable=1 runs the probe (default 0), wifi.delay_s, wifi.keep=1 leaves WL_REG_ON high.

#include <syborg_priv.h>

const TPhysAddr KSdio1Phys = 0x08110000;
const TInt KBtVregGpio = 21, KWlRegOnGpio = 24, KWlClkReqGpio = 37;
const TUint KHoGpioIotr0 = 0x00, KHoGpioGpor0 = 0x10;
const TUint KHoSysCfgIocr0 = 0x00, KHoSysCfgIocr2 = 0x08, KHoSysCfgIocr6 = 0x28, KHoSysCfgSdio1Ahb = 0x138;
const TUint KHoClkPwrSdio1Enable = 0x30, KHoClkPwrSdio1Div = 0x34;
const TUint32 KIocr0Sd1Mux = 3u << 3, KIocr0Gpio52Gpen7 = 1u << 12, KIocr6Gpio2524Mux = 1u << 19;
const TUint32 KIocr2Sd1PullMask = 0xFu << 24, KIocr2Sd1PullUp = (1u << 24) | (1u << 26);

// SDHCI (same layout as medsd)
enum
	{
	EBlockSize = 0x04, EBlockCount = 0x06, EArgument = 0x08, ETransferMode = 0x0C, ECommand = 0x0E,
	EResp0 = 0x10, EBuffer = 0x20, EPresentState = 0x24, EHostControl = 0x28, EPowerControl = 0x29,
	EClockControl = 0x2C, ETimeout = 0x2E, ESoftReset = 0x2F, EIntStatus = 0x30, EIntEnable = 0x34,
	EIntSignal = 0x38, ECapabilities = 0x40, EHostVersion = 0xFE
	};
const TUint32 KStateCmdInhibit = 1u << 0, KStateDatInhibit = 1u << 1;
const TUint32 KIntCmdComplete = 1u << 0, KIntXferComplete = 1u << 1, KIntBufWriteReady = 1u << 4, KIntBufReadReady = 1u << 5;
const TUint32 KIntError = 1u << 15, KIntErrMask = 0xFFFF0000u;
const TUint8 KResetAll = 1 << 0, KResetCmd = 1 << 1, KResetDat = 1 << 2;
const TUint16 KClkIntEn = 1 << 0, KClkIntStable = 1 << 1, KClkSdEn = 1 << 2;
const TUint KRspNone = 0, KRsp48 = 2, KRsp48B = 3, KCmdCrc = 1 << 3, KCmdIdx = 1 << 4, KCmdData = 1 << 5;
const TUint KR1 = KRsp48 | KCmdCrc | KCmdIdx, KR1B = KRsp48B | KCmdCrc | KCmdIdx;
const TUint KR4 = KRsp48, KR5 = KR1, KR6 = KR1;
const TInt KSpin = 2000000;

// SDIO / Broadcom
const TUint32 KCccrIoEnable = 0x02, KCccrIoReady = 0x03, KCccrBusIfCtrl = 0x07, KCccrCisPtr = 0x09;
const TUint32 KF1SbAddrLow = 0x1000A, KF1SbAddrMid = 0x1000B, KF1SbAddrHigh = 0x1000C, KF1ChipClkCsr = 0x1000E;
const TUint8 KClkCsrInit = 0x28, KClkCsrAlpAvail = 0x40, KClkCsrForceAlp = 0x21;	// 0x21: force HW clkreq off | force ALP
const TUint32 KSiEnumBase = 0x18000000, KSb4ByteFlag = 0x8000, KSbOffsetMask = 0x7FFF;
const TUint16 KBroadcomManfid = 0x02D0;
const TUint32 KR5ErrorBits = 0xCB00;		// COM_CRC, ILLEGAL_CMD, ERROR, FUNCTION_NUMBER, OUT_OF_RANGE

enum TWfStage { EWfNone, EWfMapped, EWfPowered, EWfHost, EWfIdle, EWfOcr, EWfRca, EWfSelected, EWfCis,
	EWfF1, EWfAlp, EWfChipId,
	// phase 2a: firmware download and boot
	EWfErom, EWfArmHalted, EWfRam, EWfFw, EWfVerified, EWfNvram, EWfArmRun, EWfHt, EWfShared, EWfF2Ready,
	// phase 2b: frames over F2, the first ioctl
	EWfFrames, EWfVerSent, EWfVer };
enum TWfErr { EWfOk, EWfErrMap, EWfErrCmd, EWfErrOcr, EWfErrIoReady, EWfErrAlp, EWfErrR5, EWfErrData,
	EWfErrErom, EWfErrStage, EWfErrRam, EWfErrVerify, EWfErrHt, EWfErrShared, EWfErrTrap, EWfErrF2,
	EWfErrRx, EWfErrIoctl };

static TLinAddr Sdio1;
static DPlatChunkHw* Sdio1Chunk;
static TDfcQue* WfQue;
static TDfc* WfDfc;
static NTimer* WfTimer;
static TBool WfKeep, WfDone, WfRan;
static TInt WfStage, WfErr;
static TUint32 WfErrStatus;			// SDHCI interrupt status / R5 flags of the failure
static TUint32 WfStep;				// command index (or step) that failed
static TUint32 WfCaps, WfHostVer, WfBaseHz, WfOcr, WfRca, WfCccrRev, WfCardCaps, WfCisPtr;
static TUint32 WfManf, WfCard, WfAlpPolls, WfClkCsr, WfChipId, WfSec, WfVregWasOn, WfMs;
// SDHCI registers at the first failure: present state, int status, transfer mode | command << 16,
// block size | block count << 16 (run 3 found the backplane stall this way: "read transfer active")
static TUint32 WfDiag[4];
static TBool WfDiagTaken;

static inline TUint32 S32(TUint aOff)            { return Reg32(Sdio1 + aOff); }
static inline void SetS32(TUint aOff, TUint32 v) { SetReg32(Sdio1 + aOff, v); }
static inline TUint16 S16(TUint aOff)            { return *(volatile TUint16*)(Sdio1 + aOff); }
static inline void SetS16(TUint aOff, TUint16 v) { *(volatile TUint16*)(Sdio1 + aOff) = v; }
static inline TUint8 S8(TUint aOff)              { return Reg8(Sdio1 + aOff); }
static inline void SetS8(TUint aOff, TUint8 v)   { SetReg8(Sdio1 + aOff, v); }

static void GpioOut(TInt aPin, TBool aHigh)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	const TUint gpor = KHwBaseGpio + KHoGpioGpor0 + (aPin >> 5) * 4;
	TUint32 v = Reg32(gpor);
	v = aHigh ? (v | (1u << (aPin & 31))) : (v & ~(1u << (aPin & 31)));
	SetReg32(gpor, v);
	const TUint iotr = KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4;
	const TUint shift = (aPin & 15) * 2;
	SetReg32(iotr, (Reg32(iotr) & ~(3u << shift)) | (2u << shift));	// 10 = output
	NKern::RestoreInterrupts(irq);
	}

static TBool GpioOutHigh(TInt aPin)
	{
	const TUint shift = (aPin & 15) * 2;
	const TBool out = ((Reg32(KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4) >> shift) & 3) == 2;
	return out && ((Reg32(KHwBaseGpio + KHoGpioGpor0 + (aPin >> 5) * 4) >> (aPin & 31)) & 1);
	}

static TInt Fail(TInt aErr, TUint32 aStep, TUint32 aStatus)
	{
	WfErr = aErr;
	WfStep = aStep;
	WfErrStatus = aStatus;
	SetS32(EIntStatus, 0xFFFFFFFFu);
	SetS8(ESoftReset, KResetCmd | KResetDat);
	for (TInt i = 0; i < KSpin && (S8(ESoftReset) & (KResetCmd | KResetDat)); i++)
		{}
	return aErr;
	}

static void TakeDiag()
	{
	if (WfDiagTaken)
		return;
	WfDiagTaken = ETrue;
	WfDiag[0] = S32(EPresentState);
	WfDiag[1] = S32(EIntStatus);
	WfDiag[2] = S32(ETransferMode);			// transfer mode | command << 16
	WfDiag[3] = S32(EBlockSize);			// block size | block count << 16
	}

static TInt WaitInt(TUint32 aMask, TUint32 aStep)
	{
	for (TInt i = 0; i < KSpin; i++)
		{
		const TUint32 st = S32(EIntStatus);
		if (st & (KIntError | KIntErrMask))
			{
			TakeDiag();
			return Fail(EWfErrCmd, aStep, st);
			}
		if (st & aMask)
			{
			SetS32(EIntStatus, st & aMask);
			return EWfOk;
			}
		}
	TakeDiag();
	return Fail(EWfErrCmd, aStep, 0xEEEE0000u);
	}

static TInt Cmd(TUint aIndex, TUint32 aArg, TUint aFlags)
	{
	const TUint32 inhibit = KStateCmdInhibit | ((aFlags & KCmdData) ? KStateDatInhibit : 0);
	TInt i;
	for (i = 0; i < KSpin && (S32(EPresentState) & inhibit); i++)
		{}
	if (i == KSpin)
		return Fail(EWfErrCmd, aIndex, 0xDDDD0000u);
	SetS32(EIntStatus, 0xFFFFFFFFu);
	SetS32(EArgument, aArg);
	SetS16(ECommand, (TUint16)(((aIndex & 0x3F) << 8) | (aFlags & 0xFF)));
	return WaitInt(KIntCmdComplete, aIndex);
	}

// CMD52 (IO_RW_DIRECT): one byte of function aFn at aAddr; returns 0..255 or -1 (WfErr set)
static TInt Cmd52(TUint aFn, TUint32 aAddr, TBool aWrite, TUint8 aData)
	{
	const TUint32 arg = (aWrite ? 1u << 31 : 0) | ((aFn & 7) << 28) | ((aAddr & 0x1FFFF) << 9) | aData;
	if (Cmd(52, arg, KR5) != EWfOk)
		return -1;
	const TUint32 r5 = S32(EResp0);
	if (r5 & KR5ErrorBits)
		{
		Fail(EWfErrR5, 52, r5);
		return -1;
		}
	return (TInt)(r5 & 0xFF);
	}

static void SetClock(TUint32 aField)
	{
	SetS16(EClockControl, 0);
	SetS16(EClockControl, (TUint16)((aField << 8) | KClkIntEn));
	for (TInt i = 0; i < KSpin && !(S16(EClockControl) & KClkIntStable); i++)
		{}
	SetS16(EClockControl, S16(EClockControl) | KClkSdEn);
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

// CMD53 byte mode read of aLen (1..512) bytes from function aFn. aBce: also set Block Count Enable (Linux's
// bcmsdhc.c leaves it clear for one block; medsd sets it for every read). aIncr: incrementing address (F1
// backplane), else fixed (the F2 frame FIFO, as Linux's sdio_readsb). A count of 512 is encoded as 0.
static TInt Cmd53Read(TUint aFn, TUint32 aAddr, TUint8* aBuf, TInt aLen, TBool aBce, TBool aIncr = ETrue)
	{
	SetS16(EBlockSize, (TUint16)((7 << 12) | aLen));	// SDMA boundary field as Linux writes it (bcmsdhc.c)
	SetS16(EBlockCount, 1);
	SetS16(ETransferMode, (TUint16)((1 << 4) | (aBce ? 1 << 1 : 0)));	// read, single block, no DMA
	const TUint32 arg = ((aFn & 7) << 28) | (aIncr ? 1u << 26 : 0) | ((aAddr & 0x1FFFF) << 9) | (aLen & 0x1FF);
	if (Cmd(53, arg, KR5 | KCmdData) != EWfOk)
		return WfErr;
	if (S32(EResp0) & KR5ErrorBits)
		return Fail(EWfErrR5, 53, S32(EResp0));
	if (WaitInt(KIntBufReadReady, 0x53) != EWfOk)
		return WfErr;
	for (TInt i = 0; i < aLen; i += 4)
		{
		const TUint32 w = S32(EBuffer);
		for (TInt j = 0; j < 4 && i + j < aLen; j++)
			aBuf[i + j] = (TUint8)(w >> (8 * j));
		}
	return WaitInt(KIntXferComplete, 0x54);
	}

static void HostPinsAndClocks()
	{
	TUint32 v = Reg32(KHwBaseSysCfg + KHoSysCfgIocr0);
	SetReg32(KHwBaseSysCfg + KHoSysCfgIocr0, (v & ~KIocr0Sd1Mux) | KIocr0Gpio52Gpen7);
	v = Reg32(KHwBaseSysCfg + KHoSysCfgIocr2);
	SetReg32(KHwBaseSysCfg + KHoSysCfgIocr2, (v & ~KIocr2Sd1PullMask) | KIocr2Sd1PullUp);
	// GPIO 37 (WLAN_CLK_REQ, bank 1 IOTR at +8, bits 10..11) back to input, as board_sysconfig
	SetReg32(KHwBaseGpio + 0x08, Reg32(KHwBaseGpio + 0x08) & ~(3u << 10));
	SetReg32(KHwBaseSysCfg + KHoSysCfgSdio1Ahb, 1);
	SetReg32(KHwBaseClkPwr + KHoClkPwrSdio1Div, 0);	// 104 MHz / 2 = 52 MHz
	SetReg32(KHwBaseClkPwr + KHoClkPwrSdio1Enable, Reg32(KHwBaseClkPwr + KHoClkPwrSdio1Enable) | 1);
	}

static void Probe()
	{
	const TUint32 t0 = TotoroPerfUs();
	Kern::Printf("totoro WF: before: IOCR0 %08x IOCR2 %08x IOCR6 %08x, GPIO21 %d GPIO24 %d, SDIO1 clk %x div %x ahb %x",
				 Reg32(KHwBaseSysCfg + KHoSysCfgIocr0), Reg32(KHwBaseSysCfg + KHoSysCfgIocr2),
				 Reg32(KHwBaseSysCfg + KHoSysCfgIocr6), GpioOutHigh(KBtVregGpio), GpioOutHigh(KWlRegOnGpio),
				 Reg32(KHwBaseClkPwr + KHoClkPwrSdio1Enable), Reg32(KHwBaseClkPwr + KHoClkPwrSdio1Div),
				 Reg32(KHwBaseSysCfg + KHoSysCfgSdio1Ahb));
	if (!Sdio1Chunk)
		{
		const TInt r = DPlatChunkHw::New(Sdio1Chunk, KSdio1Phys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
		if (r != KErrNone)
			{
			Sdio1Chunk = NULL;
			Kern::Printf("totoro WF: map SDIO1 failed %d", r);
			WfErr = EWfErrMap;
			return;
			}
		Sdio1 = Sdio1Chunk->LinearAddress();
		}
	WfStage = EWfMapped;

	// power: the shared regulator (BT keeps it on), then WL_REG_ON
	if (Reg32(KHwBaseSysCfg + KHoSysCfgIocr6) & KIocr6Gpio2524Mux)
		SetReg32(KHwBaseSysCfg + KHoSysCfgIocr6, Reg32(KHwBaseSysCfg + KHoSysCfgIocr6) & ~KIocr6Gpio2524Mux);
	WfVregWasOn = GpioOutHigh(KBtVregGpio);
	if (!WfVregWasOn)
		{
		GpioOut(KBtVregGpio, ETrue);
		NKern::Sleep(NKern::TimerTicks(50));
		}
	GpioOut(KWlRegOnGpio, EFalse);
	NKern::Sleep(NKern::TimerTicks(200));		// a full WLAN-core reset (run 3: ALP was already up at once)
	GpioOut(KWlRegOnGpio, ETrue);
	NKern::Sleep(NKern::TimerTicks(150));
	WfStage = EWfPowered;

	// host controller: full reset is fine here (nothing else uses SDIO1), 3.3 V bus power, ~400 kHz
	HostPinsAndClocks();
	Kern::NanoWait(2000000);
	SetS8(ESoftReset, KResetAll);
	for (TInt i = 0; i < KSpin && (S8(ESoftReset) & KResetAll); i++)
		{}
	WfCaps = S32(ECapabilities);
	WfHostVer = S16(EHostVersion);
	SetS8(EPowerControl, 0x0F);
	SetS8(EHostControl, 0);					// 1-bit bus
	SetS8(ETimeout, 0x0E);
	SetS32(EIntSignal, 0);
	SetS32(EIntEnable, 0x01FF00F7u);
	SetS32(EIntStatus, 0xFFFFFFFFu);
	WfBaseHz = ((WfCaps >> 8) & 0x3F) * 1000000u;
	if (!WfBaseHz)
		WfBaseHz = 52000000u;
	SetClock(ClockField(WfBaseHz, 400000u));
	Kern::NanoWait(2000000);
	WfStage = EWfHost;

	TInt r;
	if ((r = Cmd(0, 0, KRspNone)) != EWfOk)
		return;
	Kern::NanoWait(2000000);
	WfStage = EWfIdle;
	// CMD5: first without a voltage window (reads the OCR), then with the card's window until ready
	if ((r = Cmd(5, 0, KR4)) != EWfOk)
		return;
	WfOcr = S32(EResp0);
	TUint32 ocr = WfOcr;
	for (TInt t = 0; t < 100 && !(ocr & 0x80000000u); t++)
		{
		if ((r = Cmd(5, WfOcr & 0x00FFFF00u, KR4)) != EWfOk)
			return;
		ocr = S32(EResp0);
		if (!(ocr & 0x80000000u))
			NKern::Sleep(NKern::TimerTicks(10));
		}
	WfOcr = ocr;
	if (!(ocr & 0x80000000u))
		{
		Fail(EWfErrOcr, 5, ocr);
		return;
		}
	WfStage = EWfOcr;
	if ((r = Cmd(3, 0, KR6)) != EWfOk)
		return;
	WfRca = S32(EResp0) >> 16;
	WfStage = EWfRca;
	if ((r = Cmd(7, WfRca << 16, KR1B)) != EWfOk)
		return;
	for (TInt i = 0; i < KSpin && (S32(EPresentState) & KStateDatInhibit); i++)
		{}
	SetS32(EIntStatus, 0xFFFFFFFFu);
	WfStage = EWfSelected;
	SetClock(ClockField(WfBaseHz, 25000000u));	// default speed, 1-bit, for the probe

	// CCCR and the CIS manufacturer tuple (CISTPL_MANFID 0x20: manf LE16, card LE16)
	TInt b;
	if ((b = Cmd52(0, 0x00, EFalse, 0)) < 0) return;
	WfCccrRev = b;
	if ((b = Cmd52(0, 0x08, EFalse, 0)) < 0) return;
	WfCardCaps = b;
	for (TInt i = 0; i < 3; i++)
		{
		if ((b = Cmd52(0, KCccrCisPtr + i, EFalse, 0)) < 0) return;
		WfCisPtr |= (TUint32)b << (8 * i);
		}
	for (TUint32 p = WfCisPtr, n = 0; n < 32 && p < 0x20000; n++)
		{
		const TInt code = Cmd52(0, p, EFalse, 0);
		if (code < 0) return;
		if (code == 0xFF)
			break;
		const TInt link = Cmd52(0, p + 1, EFalse, 0);
		if (link < 0) return;
		if (code == 0x20 && link >= 4)
			{
			TInt m0, m1, c0, c1;
			if ((m0 = Cmd52(0, p + 2, EFalse, 0)) < 0 || (m1 = Cmd52(0, p + 3, EFalse, 0)) < 0 ||
				(c0 = Cmd52(0, p + 4, EFalse, 0)) < 0 || (c1 = Cmd52(0, p + 5, EFalse, 0)) < 0)
				return;
			WfManf = m0 | (m1 << 8);
			WfCard = c0 | (c1 << 8);
			break;
			}
		p += 2 + link;
		}
	Kern::Printf("totoro WF: OCR %08x RCA %04x CCCR %02x caps %02x CIS %05x manf %04x card %04x%s",
				 WfOcr, WfRca, WfCccrRev, WfCardCaps, WfCisPtr, WfManf, WfCard,
				 WfManf == KBroadcomManfid ? " (Broadcom)" : "");
	WfStage = EWfCis;

	// function 1 on, then the backplane's ALP clock
	if (Cmd52(0, KCccrIoEnable, ETrue, 0x02) < 0) return;
	TInt ready = 0;
	for (TInt t = 0; t < 100 && !(ready & 0x02); t++)
		{
		if ((ready = Cmd52(0, KCccrIoReady, EFalse, 0)) < 0) return;
		if (!(ready & 0x02))
			NKern::Sleep(NKern::TimerTicks(1));
		}
	if (!(ready & 0x02))
		{
		Fail(EWfErrIoReady, 3, (TUint32)ready);
		return;
		}
	WfStage = EWfF1;
	if (Cmd52(1, KF1ChipClkCsr, ETrue, KClkCsrInit) < 0) return;
	TInt csr = 0;
	for (WfAlpPolls = 0; WfAlpPolls < 100; WfAlpPolls++)
		{
		if ((csr = Cmd52(1, KF1ChipClkCsr, EFalse, 0)) < 0) return;
		if (csr & KClkCsrAlpAvail)
			break;
		NKern::Sleep(NKern::TimerTicks(1));
		}
	if (!(csr & KClkCsrAlpAvail))
		{
		WfClkCsr = csr;
		Fail(EWfErrAlp, 0x0E, (TUint32)csr);
		return;
		}
	// ALP available is not enough: until the clock is forced onto the backplane, a backplane read stalls
	// with the host waiting for data (handset runs 1-4, 2026-11-22; bcmdhd's debug path writes the same 0x21)
	if (Cmd52(1, KF1ChipClkCsr, ETrue, KClkCsrForceAlp) < 0) return;
	NKern::Sleep(NKern::TimerTicks(1));
	if ((csr = Cmd52(1, KF1ChipClkCsr, EFalse, 0)) < 0) return;
	WfClkCsr = csr;
	WfStage = EWfAlp;

	// 4-bit bus (CCCR 0x07 bus width = 2, host control bit 1) and function 1 block size 64 (FBR1 0x110),
	// as Linux's SDIO stack has them when bcmdhd attaches
	TInt bic;
	if ((bic = Cmd52(0, KCccrBusIfCtrl, EFalse, 0)) < 0 ||
		Cmd52(0, KCccrBusIfCtrl, ETrue, (TUint8)((bic & ~3) | 2)) < 0)
		return;
	SetS8(EHostControl, S8(EHostControl) | (1 << 1));
	if (Cmd52(0, 0x110, ETrue, 64) < 0 || Cmd52(0, 0x111, ETrue, 0) < 0)
		return;

	// chipcommon chip ID: window = 0x18000000 & 0xFFFF8000, then a 4-byte CMD53 read at offset | 0x8000
	if (Cmd52(1, KF1SbAddrLow, ETrue, (TUint8)((KSiEnumBase >> 8) & 0x80)) < 0 ||
		Cmd52(1, KF1SbAddrMid, ETrue, (TUint8)(KSiEnumBase >> 16)) < 0 ||
		Cmd52(1, KF1SbAddrHigh, ETrue, (TUint8)(KSiEnumBase >> 24)) < 0)
		return;
	TUint8 v[4] = { 0, 0, 0, 0 };
	WfDiagTaken = EFalse;
	if (Cmd53Read(1, (KSiEnumBase & KSbOffsetMask) | KSb4ByteFlag, v, 4, EFalse) != EWfOk)
		{
		Cmd52(0, 0x06, ETrue, 1);			// CCCR I/O abort for function 1 (result ignored)
		return;
		}
	WfChipId = v[0] | (v[1] << 8) | (v[2] << 16) | (v[3] << 24);
	WfStage = EWfChipId;
	WfErr = EWfOk;
	WfMs = (TotoroPerfUs() - t0) / 1000;
	Kern::Printf("totoro WF: chip id %08x: chip %04x rev %d package %d, ALP after %d polls (CSR %02x), %d ms",
				 WfChipId, WfChipId & 0xFFFF, (WfChipId >> 16) & 0xF, (WfChipId >> 20) & 0xF,
				 WfAlpPolls, WfClkCsr, WfMs);
	}

// ==== phase 2a: firmware download and boot (docs/drivers/bcm4330-download.md; Linux bcmdhd as reference) ====
// Boot stub staging (assp-bcm21553/include/bcm21553.h BCM_WIFI_*)
const TPhysAddr KWfStagePhys = 0x81780000;
const TUint32 KWfStageMagic = 0x31504657;		// "WFP1"
const TUint32 KWfFwOff = 0x40, KWfNvOff = 0x6C000, KWfNvMax = 0x4000, KWfStageSize = 0x70000;
const TUint32 KWfFwMax = 0x6C000 - 0x40;
const TUint32 KWfMacMagic = 0x31434D57;			// "WMC1": header words 5/6 written (WLANMAC.TXT staged or absent)
const TUint32 KWfMacOff = 0x20, KWfMacMax = 0x20;

// The phone's own MAC (WLANMAC.TXT = Android's /data/misc/wifi/.nvmac.info, "02:00:00:00:00:5A"), in normal
// order. Read once from the staging header; usable before the chip is up (the fake modem answers wlanhwinit's
// MAC read with it while S60 starts, before the 25 s bring-up).
static TUint8 WfStagedMac[6];
static TInt WfStagedMacState;				// 0 not read yet, 1 valid, -1 none
static TUint32 WfStagedMacLen;

static TInt WfHex(TUint8 c)
	{
	if (c >= '0' && c <= '9') return c - '0';
	c |= 0x20;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
	}

TBool TotoroWifiStagedMac(TUint8 aMac[6])
	{
	if (WfStagedMacState == 0)
		{
		WfStagedMacState = -1;
		DPlatChunkHw* stage = NULL;
		if (DPlatChunkHw::New(stage, KWfStagePhys, 0x1000, EMapAttrSupRo | EMapAttrCachedMax) == KErrNone)
			{
			const TLinAddr sb = stage->LinearAddress();
			const TUint32* hdr = (const TUint32*)sb;
			if (hdr[0] == KWfStageMagic && hdr[6] == KWfMacMagic && hdr[5] && hdr[5] <= KWfMacMax)
				{
				WfStagedMacLen = hdr[5];
				const TUint8* t = (const TUint8*)(sb + KWfMacOff);
				TInt nib = 0;
				TUint8 m[6] = { 0 };
				for (TUint32 i = 0; i < hdr[5] && nib < 12; i++)
					{
					const TInt d = WfHex(t[i]);
					if (d >= 0)
						{
						m[nib / 2] = (TUint8)((m[nib / 2] << 4) | d);
						++nib;
						}
					}
				TBool zero = ETrue;
				for (TInt i = 0; i < 6; i++)
					zero = zero && !m[i];
				// all zeros: dhd falls back too (dhd_custom_sec.c); a multicast address is not a station address
				if (nib == 12 && !zero && !(m[0] & 1))
					{
					for (TInt i = 0; i < 6; i++)
						WfStagedMac[i] = m[i];
					WfStagedMacState = 1;
					}
				}
			stage->Close(NULL);
			}
		if (WfStagedMacState > 0)
			Kern::Printf("totoro WF: WLANMAC.TXT %02x:%02x:%02x:%02x:%02x:%02x", WfStagedMac[0], WfStagedMac[1],
						 WfStagedMac[2], WfStagedMac[3], WfStagedMac[4], WfStagedMac[5]);
		else
			Kern::Printf("totoro WF: no WLANMAC.TXT staged (%d bytes): the chip keeps its default MAC", WfStagedMacLen);
		}
	if (WfStagedMacState <= 0)
		return EFalse;
	for (TInt i = 0; i < 6; i++)
		aMac[i] = WfStagedMac[i];
	return ETrue;
	}
// backplane (aiutils.c, aidmp.h, hndsoc.h, sbsdpcmdev.h, sbsocram.h)
const TUint32 KEromPtr = 0xFC, KEromLimit = 0xE00, KEromEnd = 0x0000000F;
const TUint32 KCoreCc = 0x800, KCoreSocram = 0x80E, KCoreSdiod = 0x829, KCoreArmCm3 = 0x82A;
const TUint32 KWrapIoctrl = 0x408, KWrapResetCtrl = 0x800;
const TUint32 KSocramCoreInfo = 0x00, KSocramBankIdx = 0x10, KSocramBankInfo = 0x40;
const TUint32 KSdiodIntStatus = 0x20, KSdiodHostIntMask = 0x24, KSdiodToSbMailbox = 0x40;
const TUint32 KSdiodToSbMailboxData = 0x48, KSdiodToHostMailboxData = 0x4C;
const TUint32 KF1Watermark = 0x10008;
const TUint8 KClkCsrHtReq = 0x10, KClkCsrForceHt = 0x02, KClkCsrHtAlpAvail = 0xC0;
const TUint32 KHostIntMask = 0x200000F0;		// I_HMB_SW_MASK | I_CHIPACTIVE
const TUint32 KSdpcmProtVersion = 4;
const TUint32 KSharedTrap = 0x400;

enum { ECoreCc, ECoreSdiod, ECoreArm, ECoreSocram, ECores };
static const TUint32 KCoreIds[ECores] = { KCoreCc, KCoreSdiod, KCoreArmCm3, KCoreSocram };
struct SWfCore { TUint32 iRev, iBase, iWrap; };
static SWfCore WfCores[ECores];
static TUint32 WfEromWords, WfRamSize, WfCoreInfo, WfFwLen, WfNvLen, WfVarLen, WfVarAddr, WfToken;
static TUint32 WfFwMs, WfVerifyBad, WfHtPolls, WfShared, WfSharedFlags, WfTrapAddr, WfF2Polls, WfIoRdy;
static TUint32 WfMailbox, WfIntStatus, WfBootMs;
static TBool WfFwTried;
static TUint32 WfWindowCur = 0xFFFFFFFFu;
static TUint8 WfVars[KWfNvMax + 8];			// processed nvram (not on the DFC stack)

// CMD53 byte mode write of aLen (4..512, a multiple of 4) bytes to function aFn, incrementing address
static TInt Cmd53Write(TUint aFn, TUint32 aAddr, const TUint8* aBuf, TInt aLen)
	{
	SetS16(EBlockSize, (TUint16)((7 << 12) | aLen));
	SetS16(EBlockCount, 1);
	SetS16(ETransferMode, 0);					// write, single block, no DMA
	const TUint32 arg = (1u << 31) | ((aFn & 7) << 28) | (1u << 26) | ((aAddr & 0x1FFFF) << 9) | (aLen & 0x1FF);
	if (Cmd(53, arg, KR5 | KCmdData) != EWfOk)
		return WfErr;
	if (S32(EResp0) & KR5ErrorBits)
		return Fail(EWfErrR5, 0x5300, S32(EResp0));
	if (WaitInt(KIntBufWriteReady, 0x55) != EWfOk)
		return WfErr;
	for (TInt i = 0; i < aLen; i += 4)
		SetS32(EBuffer, aBuf[i] | (aBuf[i + 1] << 8) | (aBuf[i + 2] << 16) | ((TUint32)aBuf[i + 3] << 24));
	return WaitInt(KIntXferComplete, 0x56);
	}

static TInt SetWindow(TUint32 aAddr)
	{
	const TUint32 w = aAddr & 0xFFFF8000u;
	if (w == WfWindowCur)
		return EWfOk;
	if (Cmd52(1, KF1SbAddrLow, ETrue, (TUint8)((w >> 8) & 0x80)) < 0 ||
		Cmd52(1, KF1SbAddrMid, ETrue, (TUint8)(w >> 16)) < 0 ||
		Cmd52(1, KF1SbAddrHigh, ETrue, (TUint8)(w >> 24)) < 0)
		{
		WfWindowCur = 0xFFFFFFFFu;
		return WfErr;
		}
	WfWindowCur = w;
	return EWfOk;
	}

// backplane access through function 1: aLen 4..64, a multiple of 4, inside one 32 KB window
static TInt BpRead(TUint32 aAddr, TUint8* aBuf, TInt aLen)
	{
	if (SetWindow(aAddr) != EWfOk)
		return WfErr;
	return Cmd53Read(1, (aAddr & KSbOffsetMask) | KSb4ByteFlag, aBuf, aLen, EFalse);
	}

static TInt BpWrite(TUint32 aAddr, const TUint8* aBuf, TInt aLen)
	{
	if (SetWindow(aAddr) != EWfOk)
		return WfErr;
	return Cmd53Write(1, (aAddr & KSbOffsetMask) | KSb4ByteFlag, aBuf, aLen);
	}

static TInt R32(TUint32 aAddr, TUint32& aValue)
	{
	TUint8 b[4];
	const TInt r = BpRead(aAddr, b, 4);
	aValue = b[0] | (b[1] << 8) | (b[2] << 16) | ((TUint32)b[3] << 24);
	return r;
	}

static TInt W32(TUint32 aAddr, TUint32 aValue)
	{
	const TUint8 b[4] = { (TUint8)aValue, (TUint8)(aValue >> 8), (TUint8)(aValue >> 16), (TUint8)(aValue >> 24) };
	return BpWrite(aAddr, b, 4);
	}

// any length (a multiple of 4), split at 64 bytes and at 32 KB windows
static TInt BpWriteBlock(TUint32 aAddr, const TUint8* aBuf, TUint32 aLen)
	{
	for (TUint32 off = 0; off < aLen; )
		{
		TUint32 n = aLen - off;
		if (n > 64)
			n = 64;
		const TUint32 toWindowEnd = 0x8000 - ((aAddr + off) & 0x7FFF);
		if (n > toWindowEnd)
			n = toWindowEnd;
		if (BpWrite(aAddr + off, aBuf + off, (TInt)n) != EWfOk)
			return WfErr;
		off += n;
		}
	return EWfOk;
	}

#define WF_TRY(x) do { if ((x) != EWfOk) return WfErr; } while (0)

// The EROM (enumeration ROM) walk of ai_scan: for each component its ID, revision, first slave address
// (register base) and first wrapper (master wrapper, else slave wrapper). Keeps the four cores we use.
static TInt EromWalk()
	{
	TUint32 erom = 0;
	WF_TRY(R32(KSiEnumBase + KEromPtr, erom));
	TUint32 p = erom;
	const TUint32 lim = erom + KEromLimit;
	TUint32 w = 0;
	while (p < lim)
		{
		WF_TRY(R32(p, w));
		p += 4;
		++WfEromWords;
		if (w == KEromEnd)
			break;
		if (!(w & 1) || (w & 0xE) != 0)			// look for the first word of a component (CIA)
			continue;
		const TUint32 cia = w;
		TUint32 cib = 0;
		WF_TRY(R32(p, cib));
		p += 4;
		const TUint32 cid = (cia >> 8) & 0xFFF, rev = cib >> 24;
		const TUint32 nmw = (cib >> 14) & 0x1F, nsw = (cib >> 19) & 0x1F, nmp = (cib >> 4) & 0x1F, nsp = (cib >> 9) & 0x1F;
		if (nsp == 0 || nmw + nsw == 0)
			continue;
		for (TUint32 i = 0; i < nmp && p < lim; )	// master port descriptors
			{
			WF_TRY(R32(p, w));
			p += 4;
			if (w & 1)
				++i;
			}
		TUint32 base = 0, wrap = 0;
		TBool bridge = EFalse;
		while (p < lim)							// address descriptors: slaves, then wrappers
			{
			WF_TRY(R32(p, w));
			if (!(w & 1))
				{
				p += 4;
				continue;
				}
			if ((w & 0x6) != 0x4)
				break;							// next component (or end)
			p += 4;
			const TUint32 st = w & 0xC0, a = w & 0xFFFFF000u;
			if (st == 0x00 && !base && !bridge)
				base = a;
			else if (st == 0x40 && !base)
				bridge = ETrue;
			else if (st == 0xC0 && nmw && !wrap)
				wrap = a;
			else if (st == 0x80 && !nmw && !wrap)
				wrap = a;
			if (w & 8)
				p += 4;							// 64-bit address: high word
			if (((w >> 4) & 3) == 3)				// size descriptor follows
				{
				TUint32 szd = 0;
				WF_TRY(R32(p, szd));
				p += 4;
				if (szd & 8)
					p += 4;
				}
			}
		if (bridge || !base)
			continue;
		for (TInt c = 0; c < ECores; c++)
			if (KCoreIds[c] == cid && !WfCores[c].iBase)
				{
				WfCores[c].iRev = rev;
				WfCores[c].iBase = base;
				WfCores[c].iWrap = wrap;
				}
		}
	for (TInt c = 0; c < ECores; c++)
		if (!WfCores[c].iBase || !WfCores[c].iWrap)
			return Fail(EWfErrErom, KCoreIds[c], erom);
	return EWfOk;
	}

// ai_core_disable(0) / ai_core_reset(0, 0) on a core's wrapper
static TInt CoreDisable(TUint32 aWrap)
	{
	TUint32 v = 0;
	WF_TRY(R32(aWrap + KWrapResetCtrl, v));
	if (v & 1)
		return EWfOk;							// already in reset
	WF_TRY(W32(aWrap + KWrapIoctrl, 0));
	WF_TRY(R32(aWrap + KWrapIoctrl, v));
	Kern::NanoWait(10000);
	WF_TRY(W32(aWrap + KWrapResetCtrl, 1));
	Kern::NanoWait(1000);
	return EWfOk;
	}

static TInt CoreReset(TUint32 aWrap)
	{
	TUint32 v = 0;
	WF_TRY(CoreDisable(aWrap));
	WF_TRY(W32(aWrap + KWrapIoctrl, 3));		// force gated clocks | clock enable
	WF_TRY(R32(aWrap + KWrapIoctrl, v));
	WF_TRY(W32(aWrap + KWrapResetCtrl, 0));
	Kern::NanoWait(1000);
	WF_TRY(W32(aWrap + KWrapIoctrl, 1));		// clock enable
	WF_TRY(R32(aWrap + KWrapIoctrl, v));
	Kern::NanoWait(1000);
	return EWfOk;
	}

// si_socram_size for the SOCRAM revision found in the EROM
static TInt RamSize()
	{
	const SWfCore& s = WfCores[ECoreSocram];
	WF_TRY(R32(s.iBase + KSocramCoreInfo, WfCoreInfo));
	TUint32 nb = (WfCoreInfo >> 4) & 0xF;
	const TUint32 bsz = WfCoreInfo & 0xF, lss = (WfCoreInfo >> 20) & 0xF;
	TUint32 size = 0;
	if (s.iRev == 0)
		size = 1u << (16 + bsz);
	else if (s.iRev < 3)
		size = (1u << (14 + bsz)) * nb;
	else if (s.iRev < 8 || s.iRev == 12)
		{
		if (lss)
			--nb;
		size = nb * (1u << (bsz + 14));
		if (lss)
			size += 1u << ((lss - 1) + 14);
		}
	else
		for (TUint32 i = 0; i < nb; i++)
			{
			TUint32 bi = 0;
			WF_TRY(W32(s.iBase + KSocramBankIdx, i));
			WF_TRY(R32(s.iBase + KSocramBankInfo, bi));
			size += 8192 * ((bi & 0x3F) + 1);
			}
	WfRamSize = size;
	if (size < 0x10000 || size > 0x100000)
		return Fail(EWfErrRam, s.iRev, WfCoreInfo);
	return EWfOk;
	}

// process_nvram_vars (bcmutils.c): drop CR, '#' comments to end of line, empty lines; LF -> NUL; length
// rounded up to 4. Then dhd adds a terminating NUL rounded up to 4 more (varsz = len + 1 -> len + 4).
static TUint32 ProcessNvram(const TUint8* aText, TUint32 aLen)
	{
	TUint32 n = 0, column = 0;
	TBool skip = EFalse;
	for (TUint32 i = 0; i < aLen && n < KWfNvMax; i++)
		{
		const TUint8 c = aText[i];
		if (c == '\r')
			continue;
		if (skip && c != '\n')
			continue;
		skip = EFalse;
		if (c == '#')
			{
			skip = ETrue;
			continue;
			}
		if (c == '\n')
			{
			if (column == 0)
				continue;
			WfVars[n++] = 0;
			column = 0;
			continue;
			}
		WfVars[n++] = c;
		++column;
		}
	while (n & 3)
		WfVars[n++] = 0;
	for (TUint32 i = 0; i < 4; i++)				// the terminating NUL, rounded up
		WfVars[n++] = 0;
	return n;
	}

static TInt Phase2()
	{
	WfFwTried = ETrue;
	const TUint32 t0 = TotoroPerfUs();
	WfWindowCur = 0xFFFFFFFFu;

	// the staged files
	DPlatChunkHw* stage = NULL;
	if (DPlatChunkHw::New(stage, KWfStagePhys, KWfStageSize, EMapAttrSupRo | EMapAttrCachedMax) != KErrNone)
		return Fail(EWfErrMap, 2, 0);
	const TLinAddr sb = stage->LinearAddress();
	const TUint32* hdr = (const TUint32*)sb;
	const TUint8* fw = (const TUint8*)(sb + KWfFwOff);
	const TUint8* nv = (const TUint8*)(sb + KWfNvOff);
	TInt r = EWfOk;
	{
	TUint32 fsum = 0, nsum = 0;
	if (hdr[0] == KWfStageMagic && hdr[1] && hdr[1] <= KWfFwMax && hdr[3] && hdr[3] <= KWfNvMax)
		{
		for (TUint32 i = 0; i < hdr[1]; i++)
			fsum += fw[i];
		for (TUint32 i = 0; i < hdr[3]; i++)
			nsum += nv[i];
		}
	if (hdr[0] != KWfStageMagic || !hdr[1] || !hdr[3] || fsum != hdr[2] || nsum != hdr[4])
		{
		Kern::Printf("totoro WF: no valid staging (magic %08x fw %d nv %d): sd boot with BCM4330.BIN + NVRAM.TXT",
					 hdr[0], hdr[1], hdr[3]);
		r = Fail(EWfErrStage, hdr[0], hdr[1]);
		goto out;
		}
	WfFwLen = hdr[1];
	WfNvLen = hdr[3];
	}

	// cores, ARM halted, SOCRAM reset, RAM size, last word cleared (dhdsdio_download_state(TRUE))
	if ((r = EromWalk()) != EWfOk) goto out;
	WfStage = EWfErom;
	Kern::Printf("totoro WF: cores cc %08x/%08x sdiod %08x/%08x arm %08x/%08x socram %08x/%08x rev %d (%d EROM words)",
				 WfCores[0].iBase, WfCores[0].iWrap, WfCores[1].iBase, WfCores[1].iWrap, WfCores[2].iBase,
				 WfCores[2].iWrap, WfCores[3].iBase, WfCores[3].iWrap, WfCores[3].iRev, WfEromWords);
	if ((r = CoreDisable(WfCores[ECoreArm].iWrap)) != EWfOk) goto out;
	WfStage = EWfArmHalted;
	if ((r = CoreReset(WfCores[ECoreSocram].iWrap)) != EWfOk) goto out;
	if ((r = RamSize()) != EWfOk) goto out;
	if ((r = W32(WfRamSize - 4, 0)) != EWfOk) goto out;
	WfStage = EWfRam;

	// firmware to RAM address 0, 64 bytes per CMD53, the tail zero-padded to 4
	WfVarLen = ProcessNvram(nv, WfNvLen);
	WfVarAddr = WfRamSize - 4 - WfVarLen;
	if (WfFwLen > WfVarAddr)
		{
		r = Fail(EWfErrRam, WfFwLen, WfVarAddr);
		goto out;
		}
	{
	const TUint32 tf = TotoroPerfUs();
	TUint8 blk[64];
	for (TUint32 off = 0; off < WfFwLen; off += 64)
		{
		TUint32 n = WfFwLen - off > 64 ? 64 : WfFwLen - off;
		for (TUint32 i = 0; i < n; i++)
			blk[i] = fw[off + i];
		while (n & 3)
			blk[n++] = 0;
		if ((r = BpWrite(off, blk, (TInt)n)) != EWfOk) goto out;
		if ((off & 0x7FFF) == 0x7FC0)
			NKern::Sleep(1);					// let the rest of the system run between 32 KB windows
		}
	WfFwMs = (TotoroPerfUs() - tf) / 1000;
	}
	WfStage = EWfFw;
	// read back samples: start, middle, the last full 16 bytes
	{
	const TUint32 at[3] = { 0, (WfFwLen / 2) & ~15u, (WfFwLen - 16) & ~15u };
	for (TInt k = 0; k < 3; k++)
		{
		TUint8 got[16];
		if ((r = BpRead(at[k], got, 16)) != EWfOk) goto out;
		for (TInt i = 0; i < 16; i++)
			if (got[i] != fw[at[k] + i])
				++WfVerifyBad;
		}
	if (WfVerifyBad)
		{
		r = Fail(EWfErrVerify, WfVerifyBad, 0);
		goto out;
		}
	}
	WfStage = EWfVerified;

	// nvram below the top of RAM, then the length token in the last word (dhdsdio_write_vars)
	if ((r = BpWriteBlock(WfVarAddr, WfVars, WfVarLen)) != EWfOk) goto out;
	{
	const TUint32 words = WfVarLen / 4;
	WfToken = (~words << 16) | (words & 0xFFFF);
	if ((r = W32(WfRamSize - 4, WfToken)) != EWfOk) goto out;
	}
	WfStage = EWfNvram;

	// release the ARM (dhdsdio_download_state(FALSE)): clear SDIO core interrupts, reset CM3 out of reset
	if ((r = W32(WfCores[ECoreSdiod].iBase + KSdiodIntStatus, 0xFFFFFFFFu)) != EWfOk) goto out;
	if ((r = CoreReset(WfCores[ECoreArm].iWrap)) != EWfOk) goto out;
	WfStage = EWfArmRun;
	Kern::Printf("totoro WF: firmware %d bytes in %d ms, nvram %d -> %d at %05x, token %08x, RAM %d KB: ARM released",
				 WfFwLen, WfFwMs, WfNvLen, WfVarLen, WfVarAddr, WfToken, WfRamSize / 1024);

	// HT clock (dhdsdio_htclk): request, wait for HT and ALP available
	{
	TInt csr = 0;
	if (Cmd52(1, KF1ChipClkCsr, ETrue, KClkCsrHtReq) < 0) { r = WfErr; goto out; }
	for (WfHtPolls = 0; WfHtPolls < 1000; WfHtPolls++)
		{
		if ((csr = Cmd52(1, KF1ChipClkCsr, EFalse, 0)) < 0) { r = WfErr; goto out; }
		if ((csr & KClkCsrHtAlpAvail) == KClkCsrHtAlpAvail)
			break;
		NKern::Sleep(1);
		}
	WfClkCsr = csr;
	if ((csr & KClkCsrHtAlpAvail) != KClkCsrHtAlpAvail)
		{
		r = Fail(EWfErrHt, 0x0E, (TUint32)csr);
		goto out;
		}
	}
	WfStage = EWfHt;

	// the firmware replaces the token with its sdpcm_shared pointer once it runs
	for (TInt t = 0; t < 200 && !WfShared; t++)
		{
		TUint32 v = 0;
		if ((r = R32(WfRamSize - 4, v)) != EWfOk) goto out;
		if (v && v != WfToken && ((~v >> 16) & 0xFFFF) != (v & 0xFFFF) && v < WfRamSize)
			WfShared = v;
		else
			NKern::Sleep(NKern::TimerTicks(10));
		}
	if (!WfShared)
		{
		r = Fail(EWfErrShared, WfRamSize - 4, WfToken);
		goto out;
		}
	if ((r = R32(WfShared, WfSharedFlags)) != EWfOk) goto out;
	if ((r = R32(WfShared + 4, WfTrapAddr)) != EWfOk) goto out;
	if (WfSharedFlags & KSharedTrap)
		{
		r = Fail(EWfErrTrap, WfSharedFlags, WfTrapAddr);
		goto out;
		}
	WfStage = EWfShared;

	// F2 bring-up as dhd_bus_init: force HT, tell the firmware our protocol version, enable F2, wait ready
	{
	TInt saveclk = Cmd52(1, KF1ChipClkCsr, EFalse, 0);
	if (saveclk < 0) { r = WfErr; goto out; }
	if (Cmd52(1, KF1ChipClkCsr, ETrue, (TUint8)(saveclk | KClkCsrForceHt)) < 0) { r = WfErr; goto out; }
	if ((r = W32(WfCores[ECoreSdiod].iBase + KSdiodToSbMailboxData, KSdpcmProtVersion << 16)) != EWfOk) goto out;
	if (Cmd52(0, KCccrIoEnable, ETrue, 0x06) < 0) { r = WfErr; goto out; }
	TInt rdy = 0;
	for (WfF2Polls = 0; WfF2Polls < 300; WfF2Polls++)
		{
		if ((rdy = Cmd52(0, KCccrIoReady, EFalse, 0)) < 0) { r = WfErr; goto out; }
		if (rdy == 0x06)
			break;
		NKern::Sleep(NKern::TimerTicks(10));
		}
	WfIoRdy = rdy;
	if (rdy != 0x06)
		{
		Cmd52(0, KCccrIoEnable, ETrue, 0x02);
		r = Fail(EWfErrF2, 3, (TUint32)rdy);
		goto out;
		}
	if ((r = W32(WfCores[ECoreSdiod].iBase + KSdiodHostIntMask, KHostIntMask)) != EWfOk) goto out;
	if (Cmd52(1, KF1Watermark, ETrue, 8) < 0) { r = WfErr; goto out; }
	// F2 block size 512 (FBR2 0x210/0x211), as bcmsdh_sdmmc's sd_f2_blocksize: frames above 512 go in blocks
	if (Cmd52(0, 0x210, ETrue, 0x00) < 0 || Cmd52(0, 0x211, ETrue, 0x02) < 0) { r = WfErr; goto out; }
	if (Cmd52(1, KF1ChipClkCsr, ETrue, (TUint8)saveclk) < 0) { r = WfErr; goto out; }
	}
	WfStage = EWfF2Ready;

	// what the firmware has said so far: interrupt status and the host mailbox (FWREADY 0x08, version << 16)
	if ((r = R32(WfCores[ECoreSdiod].iBase + KSdiodIntStatus, WfIntStatus)) != EWfOk) goto out;
	if (WfIntStatus & 0x80)
		{
		if ((r = R32(WfCores[ECoreSdiod].iBase + KSdiodToHostMailboxData, WfMailbox)) != EWfOk) goto out;
		W32(WfCores[ECoreSdiod].iBase + KSdiodToSbMailbox, 2);	// SMB_INT_ACK
		W32(WfCores[ECoreSdiod].iBase + KSdiodIntStatus, 0x80);
		}
	WfBootMs = (TotoroPerfUs() - t0) / 1000;
	WfErr = EWfOk;
	Kern::Printf("totoro WF: firmware up: shared %05x flags %08x, HT after %d polls, F2 ready after %d polls, int %08x mailbox %08x, %d ms",
				 WfShared, WfSharedFlags, WfHtPolls, WfF2Polls, WfIntStatus, WfMailbox, WfBootMs);
out:
	stage->Close(NULL);
	return r;
	}

// ==== phase 2b: SDPCM frames over F2 and the first CDC ioctl (bcm4330-download.md section 7) ====
const TUint32 KF2Fifo = 0x8000;
const TUint32 KIntFrameInd = 0x40, KIntHostMail = 0x80;
const TUint32 KF1FrameCtrl = 0x1000D;
const TUint8 KSfcRfTerm = 0x01;
const TUint32 KWlcGetVar = 262, KWlcSetVar = 263, KCdcIocError = 0x01, KCdcIocSet = 0x02;
const TInt KSdpcmHdr = 12, KCdcHdr = 16;
const TInt KIoctlMax = 1502;					// CDC_MAX_MSG_SIZE (1518) less the CDC header
const TInt KFrameMax = 2048;
static TUint8 WfFrame[KFrameMax];
static TUint8 WfSink[512];
static TUint8 WfReq[2048];					// one ioctl frame, padded to 32 or to 512-byte blocks
static TUint8 WfTmp[256];
static TUint8 WfTxSeq;
static TUint32 WfFrames, WfRxBad, WfTxMax, WfTxCredit, WfVerStatus, WfVerFlags, WfCtlOther, WfVerMs;
static TBool WfTxMaxSeen, WfVerNoCredit, WfVerTried;
static TUint32 WfFrameLog[8];				// the first frames: chan << 28 | seq << 16 | len
static char WfVer[128];
static TUint8 WfMac[6];
static TBool WfMacOk;
static TInt WfMacSetErr = 1;				// cur_etheraddr set from WLANMAC.TXT: 1 not tried, else the ioctl result
static TBool WfUp, WfOpen;					// chip brought up / transport opened by wlanldd.ldd

// One frame from the F2 FIFO into WfFrame (32 bytes first, then the rest rounded up to 32, in reads of up to
// 512, as dhdsdio_readframes). Returns its length, 0 when the FIFO is empty, <0 on a bus error (WfErr).
static TInt ReadFrame()
	{
	if (Cmd53Read(2, KF2Fifo, WfFrame, 32, EFalse, EFalse) != EWfOk)
		return -1;
	const TUint32 len = WfFrame[0] | (WfFrame[1] << 8), check = WfFrame[2] | (WfFrame[3] << 8);
	if (!(len | check))
		return 0;
	if (((len ^ check) & 0xFFFF) != 0xFFFF || len < (TUint32)KSdpcmHdr)
		{
		++WfRxBad;									// bad header: terminate the read frame (dhdsdio_rxfail)
		Cmd52(1, KF1FrameCtrl, ETrue, KSfcRfTerm);
		NKern::Sleep(1);
		return 0;
		}
	const TUint32 total = len <= 32 ? 32 : 32 + ((len - 32 + 31) & ~31u);
	for (TUint32 off = 32; off < total; )
		{
		TUint32 n = total - off;
		if (n > 512)
			n = 512;
		TUint8* dst = off + n <= (TUint32)KFrameMax ? WfFrame + off : WfSink;	// longer frames: kept in part
		if (Cmd53Read(2, KF2Fifo, dst, (TInt)n, EFalse, EFalse) != EWfOk)
			return -1;
		off += n;
		}
	++WfFrames;
	const TUint8 seq = WfFrame[4], chan = WfFrame[5] & 0xF, window = WfFrame[9];
	if (WfFrames <= 8)
		WfFrameLog[WfFrames - 1] = ((TUint32)chan << 28) | ((TUint32)seq << 16) | len;
	if ((TUint8)(window - WfTxSeq) <= 0x40)		// dhd's sanity check on the credit window
		{
		WfTxMax = window;
		WfTxMaxSeen = ETrue;
		}
	return (TInt)len;
	}

static TUint32 Le32(const TUint8* p)
	{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((TUint32)p[3] << 24);
	}

static void PutLe32(TUint8* p, TUint32 v)
	{
	p[0] = (TUint8)v;
	p[1] = (TUint8)(v >> 8);
	p[2] = (TUint8)(v >> 16);
	p[3] = (TUint8)(v >> 24);
	}

// ---- the control channel: one CDC ioctl at a time; event (1) and data (2) frames go to the LDD ----
static TUint16 WfReqId;
static TBool WfIoctlWait, WfIoctlDone;
static TUint16 WfIoctlId;
static TUint8* WfIoctlOut;
static TInt WfIoctlOutMax, WfIoctlOutLen;
static TUint32 WfIoctlFlags, WfIoctlStatus;
static TTotoroWifiRxFn WfRx;
static TAny* WfRxPtr;
static TUint32 WfEvents, WfData, WfIoctls, WfIoctlErrs, WfIoctlTimeouts;

// A control frame: the CDC header (cmd, len, flags, status) at doff; the reply to the waiting ioctl has its id.
static void ControlFrame(TUint32 aLen)
	{
	const TUint32 doff = WfFrame[7];
	if (doff < (TUint32)KSdpcmHdr || doff + KCdcHdr > aLen || aLen > (TUint32)KFrameMax)
		{
		++WfCtlOther;
		return;
		}
	const TUint8* cdc = WfFrame + doff;
	const TUint32 flags = Le32(cdc + 8);
	if (!WfIoctlWait || (flags >> 16) != WfIoctlId)
		{
		++WfCtlOther;
		return;
		}
	WfIoctlFlags = flags;
	WfIoctlStatus = Le32(cdc + 12);
	const TInt n = (TInt)(aLen - doff - KCdcHdr);
	WfIoctlOutLen = n < WfIoctlOutMax ? n : WfIoctlOutMax;
	for (TInt i = 0; WfIoctlOut && i < WfIoctlOutLen; i++)
		WfIoctlOut[i] = cdc[KCdcHdr + i];
	WfIoctlDone = ETrue;
	}

// One pass over the SDIO core's interrupts (dhdsdio_dpc, polled): ack, mailbox, then frames until empty.
// Poll pacing: KWfPollMs while frames move, wifi.idlepoll ms (default 100; 0 = always KWfPollMs) after
// KWfActiveTicks without any. Set under WfLock (Service, sends).
static TUint32 WfLastActive;
static void WfMarkActive()
	{
	WfLastActive = SyborgInterrupt::TickCount;
	}

static TInt Service()
	{
	const TUint32 sd = WfCores[ECoreSdiod].iBase;
	TUint32 st = 0;
	WF_TRY(R32(sd + KSdiodIntStatus, st));
	st &= KHostIntMask;
	if (st)
		{
		WF_TRY(W32(sd + KSdiodIntStatus, st));
		WfMarkActive();
		}
	if (st & KIntHostMail)
		{
		WF_TRY(R32(sd + KSdiodToHostMailboxData, WfMailbox));
		WF_TRY(W32(sd + KSdiodToSbMailbox, 2));		// SMB_INT_ACK
		}
	if (st & KIntFrameInd)
		for (TInt k = 0; k < 16; k++)
			{
			const TInt len = ReadFrame();
			if (len < 0)
				return WfErr;
			if (len == 0)
				break;
			const TUint chan = WfFrame[5] & 0xF;
			if (chan == 0)
				ControlFrame((TUint32)len);
			else if (chan == 1 || chan == 2)
				{
				if (chan == 1)
					++WfEvents;
				else
					++WfData;
				const TUint32 doff = WfFrame[7];
				if (WfRx && len <= KFrameMax && doff >= (TUint32)KSdpcmHdr && doff < (TUint32)len)
					(*WfRx)(WfRxPtr, (TInt)chan, WfFrame + doff, len - (TInt)doff);
				}
			}
	return EWfOk;
	}

// CMD53 block mode write of aBlocks x 512 bytes (F2 block size 512, set at F2 bring-up)
static TInt Cmd53WriteBlocks(TUint aFn, TUint32 aAddr, const TUint8* aBuf, TInt aBlocks)
	{
	SetS16(EBlockSize, (TUint16)((7 << 12) | 512));
	SetS16(EBlockCount, (TUint16)aBlocks);
	SetS16(ETransferMode, (TUint16)((1 << 5) | (1 << 1)));	// write, multi-block, block count enable
	const TUint32 arg = (1u << 31) | ((aFn & 7) << 28) | (1u << 27) | (1u << 26) | ((aAddr & 0x1FFFF) << 9) |
						(aBlocks & 0x1FF);
	if (Cmd(53, arg, KR5 | KCmdData) != EWfOk)
		return WfErr;
	if (S32(EResp0) & KR5ErrorBits)
		return Fail(EWfErrR5, 0x5310, S32(EResp0));
	for (TInt b = 0; b < aBlocks; b++)
		{
		if (WaitInt(KIntBufWriteReady, 0x57) != EWfOk)
			return WfErr;
		const TUint8* p = aBuf + 512 * b;
		for (TInt i = 0; i < 512; i += 4)
			SetS32(EBuffer, p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | ((TUint32)p[i + 3] << 24));
		}
	return WaitInt(KIntXferComplete, 0x58);
	}

// One frame to F2: padded to 32 (dhd's DHD_SDALIGN), or above 512 to whole 512-byte blocks
static TInt SendFrame(TUint8* aFrame, TUint32 aLen)
	{
	TUint32 send = (aLen + 31) & ~31u;
	if (send > 512)
		send = (aLen + 511) & ~511u;
	for (TUint32 i = aLen; i < send; i++)
		aFrame[i] = 0;
	const TInt r = send <= 512 ? Cmd53Write(2, KF2Fifo, aFrame, (TInt)send)
							   : Cmd53WriteBlocks(2, KF2Fifo, aFrame, (TInt)(send / 512));
	if (r != EWfOk)
		{
		Cmd52(0, 0x06, ETrue, 2);					// CCCR I/O abort for F2
		return r;
		}
	++WfTxSeq;
	return EWfOk;
	}

static TBool CreditOk()
	{
	const TUint8 w = (TUint8)(WfTxMax - WfTxSeq);
	return w && !(w & 0x80);
	}

// One CDC ioctl (dhdcdc_query_ioctl / set_ioctl): GET sends max(in, out) bytes and copies the reply into aOut.
// Returns the reply length (>= 0), the firmware's error (negative BCME status) or a Symbian error.
static TInt Ioctl(TUint32 aCmd, TBool aSet, const TUint8* aIn, TInt aInLen, TUint8* aOut, TInt aOutMax)
	{
	const TInt bufLen = aSet ? aInLen : (aInLen > aOutMax ? aInLen : aOutMax);
	if (bufLen < 0 || bufLen > KIoctlMax || aInLen > bufLen)
		return KErrArgument;
	if (++WfReqId == 0)
		++WfReqId;
	const TUint32 len = KSdpcmHdr + KCdcHdr + bufLen;
	memclr(WfReq, len);
	WfReq[0] = (TUint8)len;
	WfReq[1] = (TUint8)(len >> 8);
	WfReq[2] = (TUint8)~len;
	WfReq[3] = (TUint8)(~len >> 8);
	WfReq[4] = WfTxSeq;
	WfReq[7] = (TUint8)KSdpcmHdr;					// channel 0 (control), data offset 12
	PutLe32(WfReq + 12, aCmd);
	PutLe32(WfReq + 16, (TUint32)bufLen);
	PutLe32(WfReq + 20, ((TUint32)WfReqId << 16) | (aSet ? KCdcIocSet : 0));
	for (TInt i = 0; i < aInLen; i++)
		WfReq[KSdpcmHdr + KCdcHdr + i] = aIn[i];
	// credit: the firmware's window must be ahead of our sequence number (dhd's TXCTLOK)
	for (TInt t = 0; t < 50 && !CreditOk(); t++)
		{
		if (Service() != EWfOk)
			break;
		NKern::Sleep(NKern::TimerTicks(2));
		}
	WfIoctlWait = ETrue;
	WfIoctlDone = EFalse;
	WfIoctlId = WfReqId;
	WfIoctlOut = aOut;
	WfIoctlOutMax = aSet ? 0 : aOutMax;
	WfIoctlOutLen = 0;
	if (SendFrame(WfReq, len) != EWfOk)
		{
		WfIoctlWait = EFalse;
		++WfIoctlErrs;
		return KErrGeneral;
		}
	++WfIoctls;
	for (TInt t = 0; t < 400 && !WfIoctlDone; t++)
		{
		if (Service() != EWfOk)
			break;
		if (!WfIoctlDone)
			NKern::Sleep(NKern::TimerTicks(5));
		}
	WfIoctlWait = EFalse;
	if (!WfIoctlDone)
		{
		++WfIoctlTimeouts;
		return KErrTimedOut;
		}
	if (WfIoctlFlags & KCdcIocError)
		{
		++WfIoctlErrs;
		return (TInt)WfIoctlStatus < 0 ? (TInt)WfIoctlStatus : KErrGeneral;
		}
	return WfIoctlOutLen;
	}

// One data frame (SDPCM channel 2 + 4-byte BDC v2 header + Ethernet II frame) over F2
static TInt SendData(const TUint8* aFrame, TInt aLen, TUint8 aPriority)
	{
	if (!aFrame || aLen <= 0 || aLen > 1518)
		return KErrArgument;
	const TInt KBdcHdr = 4;
	const TUint32 len = KSdpcmHdr + KBdcHdr + (TUint32)aLen;
	if (len > sizeof(WfReq) - 512)
		return KErrArgument;
	memclr(WfReq, KSdpcmHdr + KBdcHdr);
	WfReq[0] = (TUint8)len;
	WfReq[1] = (TUint8)(len >> 8);
	WfReq[2] = (TUint8)~len;
	WfReq[3] = (TUint8)(~len >> 8);
	WfReq[4] = WfTxSeq;
	WfReq[5] = 2;									// SDPCM channel 2 (data)
	WfReq[7] = (TUint8)KSdpcmHdr;					// data offset 12
	WfReq[KSdpcmHdr + 0] = 2 << 4;					// BDC protocol version 2
	WfReq[KSdpcmHdr + 1] = (TUint8)(aPriority & 7);	// 802.1D priority
	WfReq[KSdpcmHdr + 2] = 0;						// flags2 (ifidx 0)
	WfReq[KSdpcmHdr + 3] = 0;						// data_offset (0 words)
	memcpy(WfReq + KSdpcmHdr + KBdcHdr, aFrame, aLen);
	for (TInt t = 0; t < 50 && !CreditOk(); t++)
		{
		if (Service() != EWfOk)
			break;
		NKern::Sleep(NKern::TimerTicks(2));
		}
	if (SendFrame(WfReq, len) != EWfOk)
		return KErrGeneral;
	return KErrNone;
	}

static TInt GetVar(const char* aName, TUint8* aOut, TInt aOutMax)
	{
	TInt n = 0;
	while (aName[n])
		++n;
	return Ioctl(KWlcGetVar, EFalse, (const TUint8*)aName, n + 1, aOut, aOutMax);
	}

// After F2 is ready: what the firmware queued at start-up, then "ver" and our MAC ("cur_etheraddr").
static TInt Phase2b()
	{
	WfVerTried = ETrue;
	const TUint32 t0 = TotoroPerfUs();
	for (TInt t = 0; t < 50; t++)
		{
		WF_TRY(Service());
		if (WfTxMaxSeen && t >= 5)
			break;
		NKern::Sleep(NKern::TimerTicks(10));
		}
	WfStage = EWfFrames;
	WfTxCredit = (TUint8)(WfTxMax - WfTxSeq);
	WfVerNoCredit = !CreditOk();
	TInt n = GetVar("ver", WfTmp, sizeof(WfTmp));
	WfStage = EWfVerSent;
	WfVerFlags = WfIoctlFlags;
	WfVerStatus = WfIoctlStatus;
	if (n < 0)
		return Fail(EWfErrIoctl, (TUint32)n, WfFrames);
	TInt i = 0;
	for (; i < n && i < (TInt)sizeof(WfVer) - 1 && WfTmp[i]; i++)
		WfVer[i] = (WfTmp[i] >= 0x20 && WfTmp[i] < 0x7F) ? (char)WfTmp[i] : ' ';
	WfVer[i] = 0;
	// The phone's own MAC before the interface goes up (dhd_preinit_ioctls does the same with
	// .nvmac.info); wifi.mac=0 keeps the firmware's default 00:90:4c:c5:12:38
	TUint8 mac[6];
	WfMacSetErr = 1;
	if (BoardConfigIntValue("wifi.mac", 1) && TotoroWifiStagedMac(mac))
		{
		static const char KName[] = "cur_etheraddr";	// name, NUL, then the 6 bytes
		TUint8 buf[sizeof(KName) + 6];
		for (TInt k = 0; k < (TInt)sizeof(KName); k++)
			buf[k] = (TUint8)KName[k];
		for (TInt k = 0; k < 6; k++)
			buf[sizeof(KName) + k] = mac[k];
		WfMacSetErr = Ioctl(KWlcSetVar, ETrue, buf, sizeof(buf), NULL, 0);
		if (WfMacSetErr > 0)
			WfMacSetErr = KErrNone;
		}
	n = GetVar("cur_etheraddr", WfTmp, 32);
	WfMacOk = n >= 6;
	for (TInt k = 0; WfMacOk && k < 6; k++)
		WfMac[k] = WfTmp[k];
	WfVerMs = (TotoroPerfUs() - t0) / 1000;
	WfStage = EWfVer;
	WfErr = EWfOk;
	Kern::Printf("totoro WF: ver: \"%s\", MAC %02x:%02x:%02x:%02x:%02x:%02x (set %d) (%d frames, tx_max %d, %d ms)",
				 WfVer, WfMac[0], WfMac[1], WfMac[2], WfMac[3], WfMac[4], WfMac[5], WfMacSetErr, WfFrames, WfTxMax,
				 WfVerMs);
	return EWfOk;
	}

static void WlanReport();
extern "C" EXPORT_C STotoroWlanStats* TotoroWlanStats();

static void HexLines(const char* aTag, const TUint8* aB, TInt aLen)
	{
	for (TInt o = 0; o < aLen; o += 32)
		{
		char t[72];
		TInt k = 0;
		static const char KHex[] = "0123456789abcdef";
		for (TInt i = o; i < aLen && i < o + 32; i++)
			{
			t[k++] = KHex[aB[i] >> 4];
			t[k++] = KHex[aB[i] & 15];
			}
		t[k] = 0;
		Kern::Printf("WF H: %s +%d: %s", aTag, o, t);
		}
	}

// The last connect's 4-way handshake, printed after everything else so the 8 KB ring keeps it. Message 1 and 2
// are whole Ethernet frames (no key material: the PMK never leaves Eapol.dll); with the passphrase,
// tools/totoro/eapol_check.py recomputes message 2's MIC offline.
static void WlanHandshakeReport()
	{
	const STotoroWlanStats& s = *TotoroWlanStats();
	if (!s.iConnects)
		{
		Kern::Printf("WF H: no connect");
		return;
		}
	Kern::Printf("WF H: conn %d (st %d info %08x) disc %d link %d keys %d (err %d) eapol tx/rx %d/%d; wpaie %d assoc ie %d",
				 s.iConnects, s.iConnectStatus, s.iConnInfo, s.iDisconnects, s.iLinkUp, s.iKeysAdded, s.iKeyErr,
				 s.iEapolTx, s.iEapolRx, s.iWpaIeErr, s.iAssocIeErr);
	const TUint32 ne = s.iEvLogPos < 8 ? s.iEvLogPos : 8;
	TUint32 ev[8];
	for (TUint32 j = 0; j < 8; j++)
		ev[j] = j < ne ? s.iEvLog[(s.iEvLogPos - ne + j) % 8] : 0;
	Kern::Printf("WF H: ev (t<<24|f<<20|s<<12|r): %08x %08x %08x %08x %08x %08x %08x %08x",
				 ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7]);
	Kern::Printf("WF H: link: data tx/rx %d/%d, tx fail %d; RSSI last %d min %d max %d dBm (%d reads)",
				 s.iDataTx, s.iDataRx, s.iTxFail, s.iRssiLast, s.iRssiMin, s.iRssiMax, s.iRssiReads);
	HexLines("ssid", s.iConnSsid, s.iConnSsidLen);
	HexLines("ie engine", s.iConnIe, s.iConnIeCopied);
	HexLines("ie assoc", s.iAssocIe, s.iAssocIeLen);
	Kern::Printf("WF H: m1 %d bytes, m2 %d bytes", s.iEapolM1Len, s.iEapolM2Len);
	HexLines("m1", s.iEapolM1, s.iEapolM1Len < sizeof(s.iEapolM1) ? s.iEapolM1Len : sizeof(s.iEapolM1));
	HexLines("m2", s.iEapolM2, s.iEapolM2Len < sizeof(s.iEapolM2) ? s.iEapolM2Len : sizeof(s.iEapolM2));
	}

extern "C" EXPORT_C void TotoroWifiReport()
	{
	if (!WfRan || !WfDone)
		{
		if (!WfRan)
			Kern::Printf("WF R: probe off (wifi.enable=0)");
		else
			Kern::Printf("WF R: probe not finished, stage %d", WfStage);
		WlanReport();
		TotoroEvReport();
		TotoroAudioReport();
		TotoroBacklightReport();
		TotoroCpReport();
		TotoroModemReportDeliveries();
		TotoroModemReportHistogram();
		WlanHandshakeReport();
		return;
		}
	Kern::Printf("WF R: %s at stage %d, error %d (step %x, status %08x), %d s after boot, %d ms, WL_REG_ON %s, BT_VREG was %s",
				 WfErr == EWfOk ? "OK" : "failed", WfStage, WfErr, WfStep, WfErrStatus, WfSec, WfMs,
				 GpioOutHigh(KWlRegOnGpio) ? "high" : "low", WfVregWasOn ? "on" : "off");
	Kern::Printf("WF R: host caps %08x version %04x base %d MHz; OCR %08x RCA %04x CCCR %02x card caps %02x",
				 WfCaps, WfHostVer, WfBaseHz / 1000000, WfOcr, WfRca, WfCccrRev, WfCardCaps);
	Kern::Printf("WF R: CIS %05x manf %04x card %04x; CLKCSR %02x after %d polls; chip id %08x (chip %04x rev %d)",
				 WfCisPtr, WfManf, WfCard, WfClkCsr, WfAlpPolls, WfChipId, WfChipId & 0xFFFF, (WfChipId >> 16) & 0xF);
	if (WfFwTried)
		{
		Kern::Printf("WF R: cores cc %08x/%08x sdiod %08x/%08x arm %08x/%08x socram %08x/%08x rev %d",
					 WfCores[0].iBase, WfCores[0].iWrap, WfCores[1].iBase, WfCores[1].iWrap, WfCores[2].iBase,
					 WfCores[2].iWrap, WfCores[3].iBase, WfCores[3].iWrap, WfCores[3].iRev);
		Kern::Printf("WF R: RAM %d KB (coreinfo %08x); fw %d bytes in %d ms, verify bad %d; nvram %d -> %d at %05x token %08x",
					 WfRamSize / 1024, WfCoreInfo, WfFwLen, WfFwMs, WfVerifyBad, WfNvLen, WfVarLen, WfVarAddr, WfToken);
		Kern::Printf("WF R: HT polls %d CSR %02x; shared %05x flags %08x trap %08x; F2 polls %d IORDY %02x; int %08x mailbox %08x; %d ms",
					 WfHtPolls, WfClkCsr, WfShared, WfSharedFlags, WfTrapAddr, WfF2Polls, WfIoRdy, WfIntStatus,
					 WfMailbox, WfBootMs);
		}
	else
		Kern::Printf("WF R: firmware stage not run (wifi.fw=0 or the probe failed)");
	if (WfVerTried)
		{
		Kern::Printf("WF R: frames %d (bad %d, other control %d), tx_max %d credit %d%s; ver status %d flags %08x, %d ms",
					 WfFrames, WfRxBad, WfCtlOther, WfTxMax, WfTxCredit, WfVerNoCredit ? " (sent without credit)" : "",
					 WfVerStatus, WfVerFlags, WfVerMs);
		Kern::Printf("WF R: first frames (chan<<28|seq<<16|len): %08x %08x %08x %08x %08x %08x %08x %08x",
					 WfFrameLog[0], WfFrameLog[1], WfFrameLog[2], WfFrameLog[3], WfFrameLog[4], WfFrameLog[5],
					 WfFrameLog[6], WfFrameLog[7]);
		Kern::Printf("WF R: ver \"%s\"", WfVer);
		Kern::Printf("WF R: MAC %02x:%02x:%02x:%02x:%02x:%02x%s (WLANMAC.TXT %s, set %d); up %d open %d; events %d data %d ioctls %d errors %d timeouts %d",
					 WfMac[0], WfMac[1], WfMac[2], WfMac[3], WfMac[4], WfMac[5], WfMacOk ? "" : " (not read)",
					 WfStagedMacState > 0 ? "used" : "absent", WfMacSetErr,
					 WfUp, WfOpen, WfEvents, WfData, WfIoctls, WfIoctlErrs, WfIoctlTimeouts);
		}
	if (WfDiagTaken)
		Kern::Printf("WF R: at the failure: present %08x int %08x xfer|cmd %08x blk|cnt %08x",
					 WfDiag[0], WfDiag[1], WfDiag[2], WfDiag[3]);
	WlanReport();
	TotoroEvReport();
	TotoroModemReportRequests();
	TotoroAudioReport();
	TotoroBacklightReport();
	TotoroCpReport();
	TotoroModemReportDeliveries();
	TotoroModemReportHistogram();
	WlanHandshakeReport();		// last: right before the restart, so the ring keeps it
	}

// ==== the persistent service (phase 3): bring-up once, keep the chip up for wlanldd.ldd ====
// All SDIO1 traffic runs under WfLock: the boot bring-up and the poller (WfQue thread) and the LDD's ioctls
// (its own thread). The poller reads frames every 20 ms while the LDD has the transport open.
static DMutex* WfLock;
static TDfc* WfPollDfc;
static NTimer* WfPollTimer;
const TInt KWfPollMs = 20;
const TUint32 KWfActiveTicks = 1024;		// ~1 s
static TInt WfIdlePollMs = 100;

static TInt WfNextPollMs()
	{
	if (WfIdlePollMs <= KWfPollMs || SyborgInterrupt::TickCount - WfLastActive < KWfActiveTicks)
		return KWfPollMs;
	return WfIdlePollMs;
	}

static void WfLockWait()
	{
	NKern::ThreadEnterCS();
	Kern::MutexWait(*WfLock);
	}

static void WfLockSignal()
	{
	Kern::MutexSignal(*WfLock);
	NKern::ThreadLeaveCS();
	}

// Probe, download, boot, "ver" + MAC. Caller holds WfLock. State left over from an earlier bring-up is reset
// first (the probe ORs the CIS pointer together, phase 2 waits for a fresh sdpcm_shared pointer).
static TBool BringUp()
	{
	WfStage = EWfNone;
	WfErr = EWfOk;
	WfStep = WfErrStatus = 0;
	WfCisPtr = WfManf = WfCard = WfChipId = 0;
	WfShared = WfSharedFlags = WfTrapAddr = WfVerifyBad = WfEromWords = 0;
	WfTxSeq = 0;
	WfTxMax = 0;
	WfTxMaxSeen = EFalse;
	WfMacOk = EFalse;
	WfDiagTaken = EFalse;
	for (TInt c = 0; c < ECores; c++)
		WfCores[c].iBase = WfCores[c].iWrap = WfCores[c].iRev = 0;
	Probe();
	if (WfErr == EWfOk && WfStage == EWfChipId && BoardConfigIntValue("wifi.fw", 1))
		Phase2();
	if (WfErr == EWfOk && WfStage == EWfF2Ready && BoardConfigIntValue("wifi.ioctl", 1))
		Phase2b();
	WfUp = WfErr == EWfOk && WfStage == EWfVer;
	WfSec = SyborgInterrupt::TickCount / 1024;
	WfDone = ETrue;
	return WfUp;
	}

static void WfDfcFn(TAny*)
	{
	WfLockWait();
	if (!WfUp)
		BringUp();
	if (!WfKeep && !WfOpen && WfUp)
		{
		GpioOut(KWlRegOnGpio, EFalse);			// WLAN core off again (BT_VREG stays: Bluetooth uses it)
		WfUp = EFalse;
		}
	WfLockSignal();
	}

static void WfTimerFn(TAny*)
	{
	WfDfc->Add();
	}

static void WfPollDfcFn(TAny*)
	{
	WfLockWait();
	const TBool open = WfOpen;
	if (open && WfUp)
		Service();
	WfLockSignal();
	if (open)
		WfPollTimer->OneShot(NKern::TimerTicks(WfNextPollMs()), EFalse);
	}

static void WfPollTimerFn(TAny*)
	{
	WfPollDfc->Add();
	}

extern "C" EXPORT_C TInt TotoroWifiOpen(TTotoroWifiRxFn aRx, TAny* aPtr)
	{
	if (!WfLock)
		return KErrNotSupported;					// wifi.enable=0
	WfLockWait();
	if (WfOpen)
		{
		WfLockSignal();
		return KErrInUse;
		}
	if (!WfUp)
		BringUp();
	const TInt r = WfUp ? KErrNone : KErrNotReady;
	if (r == KErrNone)
		{
		WfRx = aRx;
		WfRxPtr = aPtr;
		WfOpen = ETrue;
		WfMarkActive();
		}
	WfLockSignal();
	if (r == KErrNone)
		WfPollTimer->OneShot(NKern::TimerTicks(KWfPollMs), EFalse);
	Kern::Printf("totoro WF: transport open %d (stage %d, error %d)", r, WfStage, WfErr);
	return r;
	}

extern "C" EXPORT_C void TotoroWifiClose()
	{
	if (!WfLock)
		return;
	WfLockWait();
	WfOpen = EFalse;
	WfRx = NULL;
	WfRxPtr = NULL;
	WfLockSignal();
	WfPollTimer->Cancel();
	Kern::Printf("totoro WF: transport closed (chip stays up): events %d data %d ioctls %d (errors %d, timeouts %d)",
				 WfEvents, WfData, WfIoctls, WfIoctlErrs, WfIoctlTimeouts);
	}

extern "C" EXPORT_C TInt TotoroWifiIoctl(TUint32 aCmd, TBool aSet, const TUint8* aIn, TInt aInLen,
										 TUint8* aOut, TInt aOutMax)
	{
	if (!WfLock)
		return KErrNotSupported;
	WfLockWait();
	const TInt r = WfUp ? Ioctl(aCmd, aSet, aIn, aInLen, aOut, aOutMax) : KErrNotReady;
	WfLockSignal();
	return r;
	}

extern "C" EXPORT_C TInt TotoroWifiSendData(const TUint8* aFrame, TInt aLen, TUint8 aPriority)
	{
	if (!WfLock)
		return KErrNotSupported;
	WfLockWait();
	const TBool wasIdle = WfNextPollMs() > KWfPollMs;
	const TInt r = WfUp ? SendData(aFrame, aLen, aPriority) : KErrNotReady;
	WfMarkActive();
	const TBool open = WfOpen;
	WfLockSignal();
	// the poller may be sleeping its idle interval: bring the next poll forward so the answer
	// comes back at the active pace (if the timer is already re-armed by the poll DFC, OneShot
	// just fails with KErrInUse and that poll stands)
	if (open && wasIdle)
		{
		WfPollTimer->Cancel();
		WfPollTimer->OneShot(NKern::TimerTicks(1), EFalse);
		}
	return r;
	}

static STotoroWlanStats WlanStats;

extern "C" EXPORT_C STotoroWlanStats* TotoroWlanStats()
	{
	return &WlanStats;
	}

_LIT(KWlanLddQueName, "TotoroWlan");
static TDfcQue* WlanLddQue;

extern "C" EXPORT_C TInt TotoroWlanDfcQ(TDfcQue*& aQue)
	{
	if (!WlanLddQue)								// first load only (the LDD's Install, a thread context)
		{
		const TInt r = Kern::DfcQCreate(WlanLddQue, 27, &KWlanLddQueName);
		if (r != KErrNone)
			{
			WlanLddQue = NULL;
			return r;
			}
		}
	aQue = WlanLddQue;
	return KErrNone;
	}

static void WlanReport()
	{
	const STotoroWlanStats& s = WlanStats;
	Kern::Printf("WF R: wlanldd: pdd loads %d, ldd loads %d, channels %d, management opens %d",
				 s.iPddLoads, s.iLddLoads, s.iChannels, s.iOpens);
	if (!s.iOpens)
		return;
	Kern::Printf("WF R: wlanldd: opens %d init %d setup %d; commands %d indications %d; events %d (event v%d, bss v%d)",
				 s.iOpens, s.iInitErr, s.iSetupErr, s.iCommands, s.iIndications, s.iEvents, s.iEventVersion,
				 s.iBssVersion);
	Kern::Printf("WF R: wlanldd: scans %d (last escan %d, status %d): results %d dup %d dropped %d bad events %d, delivered %d",
				 s.iScans, s.iScanStartErr, s.iScanStatus, s.iScanResults, s.iScanDup, s.iScanDropped,
				 s.iScanBadEvents, s.iRxDelivered);
	if (s.iConnects || s.iKeysAdded || s.iEapolTx || s.iEapolRx || s.iDataTx || s.iDataRx)
		{
		Kern::Printf("WF R: wlanldd: conn %d (st %d info %08x ie %d) disc %d link %d keys %d (err %d) eapol tx/rx %d/%d (att %d ok %d arm %d) data %d/%d ud %d",
					 s.iConnects, s.iConnectStatus, s.iConnInfo, s.iConnIeLen, s.iDisconnects, s.iLinkUp, s.iKeysAdded,
					 s.iKeyErr, s.iEapolTx, s.iEapolRx, s.iEapolTxAtt, s.iEapolRxOk, s.iEapolRxArm, s.iDataTx, s.iDataRx,
					 s.iUserDataEnabled);
		const TUint32 ne = s.iEvLogPos < 8 ? s.iEvLogPos : 8;
		if (ne)
			{
			TUint32 ev[8];
			for (TUint32 j = 0; j < 8; j++)
				ev[j] = j < ne ? s.iEvLog[(s.iEvLogPos - ne + j) % 8] : 0;
			Kern::Printf("WF R: ev (t<<24|f<<20|s<<12|r): %08x %08x %08x %08x %08x %08x %08x %08x",
						 ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7]);
			}
		for (TUint32 j = 0; j < 2 && j < s.iKeysAdded; j++)
			{
			const STotoroWlanStats::SKey& k = s.iKeyLog[j];
			Kern::Printf("WF R: key %d: cipher %d idx %d len %d mac %02x:%02x:%02x:%02x:%02x:%02x def %d -> algo %d r %d; nonzero(+8..) %08x%08x",
						 j, k.iCipher, k.iIdx, k.iLen, k.iMac[0], k.iMac[1], k.iMac[2], k.iMac[3], k.iMac[4], k.iMac[5],
						 k.iDefault, k.iAlgo, k.iResult, (TUint32)(k.iNonZero >> 32), (TUint32)k.iNonZero);
			}
		if (s.iDataTx0Len)
			{
			const TUint8* b = s.iDataTx0;
			Kern::Printf("WF R: data tx0 (%d up %d): %02x%02x%02x%02x%02x%02x %02x%02x%02x%02x%02x%02x %02x%02x | %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
						 s.iDataTx0Len, s.iDataTx0Up, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10],
						 b[11], b[12], b[13], b[14], b[15], b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23]);
			}
		}
	const TUint32 n = s.iOidPos < (TUint32)KWlanOidLog ? s.iOidPos : (TUint32)KWlanOidLog;
	for (TUint32 i = 0; i < n; i += 8)
		{
		TUint32 v[8];
		for (TUint32 j = 0; j < 8; j++)
			v[j] = i + j < n ? s.iOidLog[(s.iOidPos - n + i + j) % KWlanOidLog] : 0;
		Kern::Printf("WF R: oids (id<<24|result): %08x %08x %08x %08x %08x %08x %08x %08x",
					 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		}
	const TUint32 ns = s.iScanLogPos < (TUint32)KWlanScanLog ? s.iScanLogPos : (TUint32)KWlanScanLog;
	for (TUint32 i = s.iScanLogPos - ns; i != s.iScanLogPos; ++i)
		{
		const STotoroWlanStats::SScan& sl = s.iScanLog[i % KWlanScanLog];
		const TUint8* r = sl.iRaw;
		Kern::Printf("WF R: scan %d: mode %x ssid %d nch %d -> res %d dup %d st %d (ch %d rcpi %d cap %04x ie %d fl %02x flen %d)",
					 i, r[0], r[4], sl.iNch, sl.iResults, sl.iDup, sl.iStatus, sl.iCh, sl.iRcpi, sl.iCap, sl.iIeLen,
					 sl.iIeFlags, sl.iFrameLen);
		}
	if (s.iDirRsnLen)
		{
		const TUint8* b = s.iDirRsn;
		Kern::Printf("WF R: dir RSN (%d): %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
					 s.iDirRsnLen, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12],
					 b[13], b[14], b[15]);
		if (s.iDirRsnLen > 16)
			Kern::Printf("WF R: dir RSN +16: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
						 b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23], b[24], b[25], b[26], b[27], b[28],
						 b[29], b[30], b[31]);
		}
	}

extern "C" EXPORT_C TInt TotoroWifiMac(TUint8* aMac)
	{
	if (!WfMacOk)
		return KErrNotReady;
	for (TInt i = 0; i < 6; i++)
		aMac[i] = WfMac[i];
	return KErrNone;
	}

void TotoroWifiInit()
	{
	if (!BoardConfigIntValue("wifi.enable", 0))
		return;
	WfKeep = BoardConfigIntValue("wifi.keep", 0) != 0;
	WfIdlePollMs = BoardConfigIntValue("wifi.idlepoll", 100);
	const TInt delayS = BoardConfigIntValue("wifi.delay_s", 25);
	_LIT(KWfQueName, "TotoroWifi");
	_LIT(KWfLockName, "TotoroWifiLock");
	if (Kern::DfcQCreate(WfQue, 26, &KWfQueName) != KErrNone)
		return;
	WfDfc = new TDfc(WfDfcFn, NULL, WfQue, 1);
	WfTimer = new NTimer(WfTimerFn, NULL);
	WfPollDfc = new TDfc(WfPollDfcFn, NULL, WfQue, 2);
	WfPollTimer = new NTimer(WfPollTimerFn, NULL);
	if (!WfDfc || !WfTimer || !WfPollDfc || !WfPollTimer ||
		Kern::MutexCreate(WfLock, KWfLockName, KMutexOrdGeneral1) != KErrNone)
		{
		WfLock = NULL;
		return;
		}
	WfRan = ETrue;
	WfTimer->OneShot(NKern::TimerTicks(delayS * 1000), EFalse);
	Kern::Printf("totoro WF: BCM4330 bring-up in %d s%s, poll %d ms (idle %d ms)", delayS, WfKeep ? ", keep on" : "",
				 KWfPollMs, WfIdlePollMs > KWfPollMs ? WfIdlePollMs : KWfPollMs);
	}
