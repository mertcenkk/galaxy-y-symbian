/*
 * totoro (Samsung GT-S5360, BCM21553) input kernel extension: keypad + touch.
 * Original code (MIT), part of symbian-s5360.
 *
 * Polled from a DFC every KPollTicks nanokernel ticks (~20 ms):
 *  - Keypad: the BCM keypad block (0x088CE080, inside the GPIO page) as Linux
 *    configured it; status KPSSR0 is active low, bit = col + (row % 4) * 8
 *    (drivers/input/keyboard/bcm_keypad.c, board-totoro.c newKeymap).
 *  - Touch: Silicon Labs F760 at I2C 0x20 on a GPIO bit-banged bus, SCL GPIO 26,
 *    SDA GPIO 27, ~3 us half period like Linux's i2c-gpio. Report: write
 *    {0xAA, 0x02}, read 13 bytes; buf[0] & 0xF = touches, point 1 X = buf[3..4],
 *    Y = buf[5..6] (big endian), buf[1] = capacitive Menu/Back keys
 *    (drivers/input/touchscreen/silabs_f760_totoro.c).
 * Events go to Kern::AddEvent; a digitiser HAL reports the 240x320 area.
 * Every event is also logged (log ring) and counted in breadcrumb words 41-47.
 */

#include <kernel/kernel.h>
#include <kernel/kern_priv.h>	// hang dump: DThread, DSession, RMessageK, DObjectCon
#include <e32hal.h>
#include <u32hal.h>
#include <e32keys.h>
#include <syborg.h>

// ---- GPIO (plat-bcmap/gpio.c) ------------------------------------------
static inline TUint32 GpioIotr(TInt aPin)  { return KHwBaseGpio + 0x00 + (aPin >> 4) * 4; }
static inline TUint32 GpioGpor(TInt aPin)  { return KHwBaseGpio + 0x10 + (aPin >> 5) * 4; }
static inline TUint32 GpioGpips(TInt aPin) { return KHwBaseGpio + 0x18 + (aPin >> 5) * 4; }
const TUint32 KGpioDirInput  = 1;		// GPIO_INPUT_INTERRUPT, as Linux's direction_input
const TUint32 KGpioDirOutput = 2;

static void GpioDir(TInt aPin, TUint32 aDir)
	{
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 a = GpioIotr(aPin), sh = (aPin & 15) << 1;
	SetReg32(a, (Reg32(a) & ~(3u << sh)) | (aDir << sh));
	NKern::RestoreInterrupts(irq);
	}

static void GpioOutLow(TInt aPin)
	{
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 a = GpioGpor(aPin);
	SetReg32(a, Reg32(a) & ~(1u << (aPin & 31)));
	NKern::RestoreInterrupts(irq);
	}

static inline TInt GpioGet(TInt aPin)
	{
	return (Reg32(GpioGpips(aPin)) >> (aPin & 31)) & 1;
	}

// ---- bit-banged I2C (open drain: release = input, low = output 0) ------
const TInt KPinScl = 26;
const TInt KPinSda = 27;
const TInt KPinTspInt = 30;
const TUint32 KI2cHalfNs = 3000;

static inline void Hold() { Kern::NanoWait(KI2cHalfNs); }
static inline void SclHigh() { GpioDir(KPinScl, KGpioDirInput); }
static inline void SclLow()  { GpioOutLow(KPinScl); GpioDir(KPinScl, KGpioDirOutput); }
static inline void SdaHigh() { GpioDir(KPinSda, KGpioDirInput); }
static inline void SdaLow()  { GpioOutLow(KPinSda); GpioDir(KPinSda, KGpioDirOutput); }

static TBool SclWaitHigh()
	{
	SclHigh();
	for (TInt i = 0; i < 1000; i++)		// clock stretching, bounded (~3 ms)
		{
		if (GpioGet(KPinScl))
			return ETrue;
		Hold();
		}
	return EFalse;
	}

static void I2cStart()
	{
	SdaHigh(); SclWaitHigh(); Hold();
	SdaLow(); Hold();
	SclLow(); Hold();
	}

static void I2cStop()
	{
	SdaLow(); Hold();
	SclWaitHigh(); Hold();
	SdaHigh(); Hold();
	}

static TBool I2cWriteByte(TUint8 aByte)		// returns ETrue on ACK
	{
	for (TInt b = 7; b >= 0; b--)
		{
		if (aByte & (1 << b)) SdaHigh(); else SdaLow();
		Hold();
		if (!SclWaitHigh()) return EFalse;
		Hold();
		SclLow();
		}
	SdaHigh(); Hold();
	if (!SclWaitHigh()) return EFalse;
	TBool ack = !GpioGet(KPinSda);
	Hold();
	SclLow(); Hold();
	return ack;
	}

static TUint8 I2cReadByte(TBool aAck)
	{
	TUint8 v = 0;
	SdaHigh();
	for (TInt b = 7; b >= 0; b--)
		{
		Hold();
		SclWaitHigh();
		if (GpioGet(KPinSda)) v |= (1 << b);
		Hold();
		SclLow();
		}
	if (aAck) SdaLow(); else SdaHigh();
	Hold();
	SclWaitHigh(); Hold();
	SclLow();
	SdaHigh(); Hold();
	return v;
	}

const TUint8 KF760Addr = 0x20;
const TInt KF760ReportLen = 13;

static TBool F760ReadReport(TUint8* aBuf)
	{
	I2cStart();
	TBool ok = I2cWriteByte(KF760Addr << 1) && I2cWriteByte(0xAA) && I2cWriteByte(0x02);
	I2cStop();
	if (!ok)
		return EFalse;
	I2cStart();
	ok = I2cWriteByte((KF760Addr << 1) | 1);
	if (ok)
		for (TInt i = 0; i < KF760ReportLen; i++)
			aBuf[i] = I2cReadByte(i < KF760ReportLen - 1);
	I2cStop();
	return ok;
	}

// ---- power key: MAX8986 PMU on I2C1 (0x088A0020), Linux ponkey-max8986.c --
// READ ONLY: the PMU also sets the phone's regulators. ENV2 (0x4D) bit 0 is the
// debounced PWRONB state; INT1 (read clears it) is never touched. The I2C1
// controller (Linux i2c-bcm1161.c, polled here) was set up by Linux before kexec.
const TUint32 KI2c1 = KHwBaseWdt2 - 0x10 + 0x20;		// in the WDT page the variant maps
enum
	{
	KI2cCs = 0x00, KI2cTim = 0x04, KI2cDat = 0x08, KI2cTout = 0x0C,
	KI2cRcm = 0x10, KI2cFcr = 0x1C, KI2cIer = 0x24, KI2cIsr = 0x28, KI2cClkEn = 0x2C
	};
// Linux gates the controller between transfers (clock-21553.c i2c1: CLKPWR HSBSC_ENABLE; the
// driver clears CLKEN autosense while it runs): CWM leaves it off, so turn both on first
const TUint KHoClkPwrHsbscEnable = 0x1B8;
const TUint8 KClkEnAutosense = 0x80;
const TUint8 KCsEn = 0x01, KCsStart = 0x02, KCsStop = 0x04, KCsRead = 0x06, KCsAck = 0x08,
	KCsScl = 0x40, KCsSda = 0x80, KCsCmdMask = 0x06;
const TUint8 KIsrBusy = 0x80, KIsrDone = 0x08, KIsrErr = 0x04, KIsrNoAck = 0x01;
const TUint8 KPmuAddr = 0x08, KPmuEnv2 = 0x4D, KEnv2PowerOnB = 0x01;
const TUint8 KPmuA9OpMod = 0xE7, KPmuA9LdoCtrl = 0xE8;	// MAX8986 ALDO9 = touch_vcc (2.9 V)
const TInt KI2cSpin = 100000;
// crumb word 52 (the board-config check's, no longer needed): power key state after the reset:
// 0x1EEE0000 | poll of the last change (EE: ENV2 read), 0xE.. errors
const TInt KCrumbPower = 52;

static TBool I2cIdle()
	{
	for (TInt i = 0; i < KI2cSpin; i++)
		if (!(Reg8(KI2c1 + KI2cIsr) & KIsrBusy))
			return ETrue;
	return EFalse;
	}

// one command; the session-done status (-1: timeout or bus error)
static TInt I2cCmd(TUint8 aCs, TBool aClearCmd)
	{
	if (!I2cIdle())
		return -1;
	SetReg8(KI2c1 + KI2cCs, aCs);
	TUint8 isr = 0;
	for (TInt i = 0; i < KI2cSpin && !(isr = Reg8(KI2c1 + KI2cIsr) & 0x0F); i++)
		{}
	SetReg8(KI2c1 + KI2cIsr, isr);			// write 1 to clear
	if (aClearCmd)
		SetReg8(KI2c1 + KI2cCs, Reg8(KI2c1 + KI2cCs) & ~KCsCmdMask);
	return (isr & KIsrDone) && !(isr & KIsrErr) ? isr : -1;
	}

static TBool I2cOut(TUint8 aByte)			// ETrue: acknowledged
	{
	if (!I2cIdle())
		return EFalse;
	SetReg8(KI2c1 + KI2cCs, KCsSda | KCsScl | KCsEn);
	SetReg8(KI2c1 + KI2cDat, aByte);
	TUint8 isr = 0;
	for (TInt i = 0; i < KI2cSpin && !(isr = Reg8(KI2c1 + KI2cIsr) & 0x0F); i++)
		{}
	SetReg8(KI2c1 + KI2cIsr, isr);
	return (isr & KIsrDone) && !(isr & (KIsrErr | KIsrNoAck)) && !(Reg8(KI2c1 + KI2cCs) & KCsAck);
	}

static void I2c1EnsureInit()
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	SetReg32(KHwBaseSysCfg + 0x1C, Reg32(KHwBaseSysCfg + 0x1C) | (1u << 21));	// SYSCFG_IOCR3_TWIF_ENB
	if (!(Reg32(KHwBaseClkPwr + KHoClkPwrHsbscEnable) & 1))
		SetReg32(KHwBaseClkPwr + KHoClkPwrHsbscEnable, 1);
	if (Reg8(KI2c1 + KI2cClkEn) & KClkEnAutosense)
		SetReg8(KI2c1 + KI2cClkEn, Reg8(KI2c1 + KI2cClkEn) & ~KClkEnAutosense);
	if ((Reg8(KI2c1 + KI2cCs) & idle) != idle)
		{
		// Cold-boot init matching Linux bcm1161_i2c_enable_controller()
		SetReg8(KI2c1 + KI2cCs, KCsSda | KCsScl);
		SetReg8(KI2c1 + KI2cRcm, 0);
		SetReg8(KI2c1 + KI2cTim, 0x6B);
		SetReg8(KI2c1 + KI2cIsr, 0x0F);
		SetReg8(KI2c1 + KI2cIer, 0);
		*(volatile TUint16*)(KI2c1 + KI2cTout) = 0x00FF;
		SetReg8(KI2c1 + KI2cFcr, 0x80);
		SetReg8(KI2c1 + KI2cCs, idle);
		}
	}

// read one PMU register via the variant's shared atomic I2C1 helper. -1 on error.
static TInt PmuRead(TUint8 aReg)
	{
	return TotoroI2c1Read(KPmuAddr, aReg);
	}

// write one PMU register (used only for ALDO9 touch_vcc on cold boot when read-check shows it OFF)
static TBool PmuWrite(TUint8 aReg, TUint8 aVal)
	{
	return TotoroI2c1Write(KPmuAddr, aReg, aVal);
	}

// ---- F760 data-ready (TSP_INT, GPIO 30): read the report only when the chip has one -------
// Linux (silabs_f760_totoro.c) takes a falling-edge IRQ on GPIO 30 per report. Here the GPIO
// block only latches that edge (GPITR falling, GPIMR bit set, status in GPISR, cleared by
// GPICR as Linux's gpio_irq_ack); the INTC's GPIO lines stay masked, so nothing interrupts.
// PollTouch reads over I2C when the edge latched, the line is low, or a touch is in progress;
// a safety read every KTouchSafetyPolls catches a missed edge and turns the gate off.
const TUint32 KHoGpioGpimr0 = 0x30, KHoGpioGpicr0 = 0x38, KHoGpioGpitr1 = 0x44, KHoGpioGpisr0 = 0x50;
const TUint32 KGpioFallingEdge = 2;
const TInt KTouchSafetyPolls = 25;		// ~0.5 s
const TInt KTouchMissedMax = 3;			// touches found only by safety reads -> gate off

static void TouchIntInit()
	{
	const TUint32 bit = 1u << KPinTspInt;
	GpioDir(KPinTspInt, KGpioDirInput);	// GPIO_INPUT_INTERRUPT, as gpio_direction_input
	TInt irq = NKern::DisableAllInterrupts();
	const TUint32 sh = (KPinTspInt & 15) << 1;
	SetReg32(KHwBaseGpio + KHoGpioGpitr1, (Reg32(KHwBaseGpio + KHoGpioGpitr1) & ~(3u << sh)) | (KGpioFallingEdge << sh));
	SetReg32(KHwBaseGpio + KHoGpioGpimr0, Reg32(KHwBaseGpio + KHoGpioGpimr0) | bit);
	SetReg32(KHwBaseGpio + KHoGpioGpicr0, Reg32(KHwBaseGpio + KHoGpioGpicr0) | bit);
	NKern::RestoreInterrupts(irq);
	}

// ETrue if a falling edge latched since the last call (and clears it), or the line is low now
static TBool TouchIntPending()
	{
	const TUint32 bit = 1u << KPinTspInt;
	TBool edge = (Reg32(KHwBaseGpio + KHoGpioGpisr0) & bit) != 0;
	if (edge)
		{
		TInt irq = NKern::DisableAllInterrupts();
		SetReg32(KHwBaseGpio + KHoGpioGpicr0, Reg32(KHwBaseGpio + KHoGpioGpicr0) | bit);
		NKern::RestoreInterrupts(irq);
		}
	return edge || !GpioGet(KPinTspInt);
	}

static void TouchPowerEnsureOn()
	{
	// board_sysconfig(SYSCFG_TOUCH, SYSCFG_INIT): disable internal pull on GPIO 30 (TSP_INT)
	SetReg32(KHwBaseGpio + 0x20, Reg32(KHwBaseGpio + 0x20) & 0xBFFFFFFFu);
	TInt op = PmuRead(KPmuA9OpMod);
	if (op >= 0 && (op & 0x0C) != 0)
		{
		// Cold boot: ALDO9 (touch_vcc) is OFF -> set 2.9 V (0x11) and enable active ON / DSM OFF (0x22)
		PmuWrite(KPmuA9LdoCtrl, 0x11);
		PmuWrite(KPmuA9OpMod, 0x22);
		Kern::NanoWait(200000000);		// 200 ms F760 power-up settling (silabs_f760_totoro.c)
		Kern::Printf("totoro touch: enabled MAX8986 ALDO9 (was 0x%02x)", op);
		}
	}

// ---- keypad (bcm_keypad.c) ---------------------------------------------
const TUint32 KHoKeypadBase = 0x80;					// keypad block at GPIO page + 0x80
const TUint32 KHoKeypadKpcr   = KHoKeypadBase + 0x00;
const TUint32 KHoKeypadKpior  = KHoKeypadBase + 0x04;
const TUint32 KHoKeypadKpssr0 = KHoKeypadBase + 0x20;
const TUint32 KHoKeypadKpicr0 = KHoKeypadBase + 0x38;
const TUint32 KHoKeypadKpicr1 = KHoKeypadBase + 0x3C;

static void KeypadInit()
	{
	// Cold-boot support (board-totoro.c bcm_keypad_config_iocr(3, 1) + bcm_keypad.c probe):
	// mux 3 rows / 1 col in SYSCFG IOCR1, configure KPIOR + KPCR (32 ms debounce, pull-up).
	SetReg32(KHwBaseSysCfg + 0x04, (Reg32(KHwBaseSysCfg + 0x04) & ~0xFFFFu) | 0x0107u);
	if ((Reg32(KHwBaseGpio + KHoKeypadKpcr) & 1u) == 0u)
		{
		SetReg32(KHwBaseGpio + KHoKeypadKpior, 0xFF000000u);
		SetReg32(KHwBaseGpio + KHoKeypadKpcr, 1u);
		SetReg32(KHwBaseGpio + KHoKeypadKpcr, 0x0020DD03u);
		SetReg32(KHwBaseGpio + KHoKeypadKpicr0, 0xFFFFFFFFu);
		SetReg32(KHwBaseGpio + KHoKeypadKpicr1, 0xFFFFFFFFu);
		Kern::Printf("totoro keypad: initialised KPCR for cold boot");
		}
	}

struct SKey { TUint32 iBit; TInt iScanCode; const char* iName; };
static const SKey KKeys[] =
	{
	{ 1u << 0,  EStdKeyIncVolume,    "VolUp" },		// row 0 col 0
	{ 1u << 8,  EStdKeyDecVolume,    "VolDown" },	// row 1 col 0
	{ 1u << 16, EStdKeyApplication0, "Home" },		// row 2 col 0
	{ 1u << 17, EStdKeyYes,          "Menu" },		// row 2 col 1: 5800 Call
	{ 1u << 25, EStdKeyNo,           "Back" },		// row 3 col 1: 5800 End
	};
const TInt KNumKeys = sizeof(KKeys) / sizeof(KKeys[0]);

// ---- breadcrumb (words 41..47) -----------------------------------------
enum
	{
	ECrumbKeyEvents = 41, ECrumbTouchReads, ECrumbI2cErrors, ECrumbTouchEvents,
	ECrumbLastXY, ECrumbLastRaw01, ECrumbPolls
	};

// ---- the extension ------------------------------------------------------
const TInt KPollTicks = 20;		// ~20 ms at 977 us per tick
const TInt KLcdWidth = 240, KLcdHeight = 320;

class DTotoroInput : public DBase
	{
public:
	DTotoroInput();
	TInt Create();
	static void PollDfc(TAny* aPtr);
	static TInt HalFunction(TAny* aPtr, TInt aFunction, TAny* a1, TAny* a2);
private:
	void PollKeys();
	void PollPower();
	void PollTouch();
	void Event(const TRawEvent& aEvent);
	void Pen(TRawEvent::TType aType, TInt aX, TInt aY);
public:
	NTimer iTimer;
	TDfc iDfc;
	TUint32 iKeyState;
	TInt iChordPolls;	// VolUp + VolDown + Home held -> clean reset to recovery
	TBool iPenDown;
	TInt iX, iY;
	TBool iTouchKeyDown;
	TInt iTouchKeyCode;
	TBool iExyin;		// qembian's exyin owns the digitiser (board config exyin.*)
	TBool iPowerDown;
	TBool iPowerLong;		// held past KPowerLongTicks: EStdKeyDevice2 is down
	TUint32 iPowerDownTick;
	void KeyPress(TInt aScan, TBool aDown, const char* aName);
	TInt iPowerIdle;		// ENV2 bit 0 at the first read (-1: none yet): not held at boot
	TInt iPowerErrors, iPowerPolls;
	TInt iPicW, iPicX;	// exyin: the screen's columns on the panel (lcd.width / 2, centred)
	TBool iTouchGate;		// touch.gate: read the F760 only on TSP_INT (TouchIntPending)
	TInt iTouchSafety;		// polls since the last read
	TInt iTouchMissed;		// touches only a safety read found
	TUint32 iTouchSkipped;	// reads saved by the gate (reported every 30 s)
	TInt iStatPolls;
	TBool iTouchTrace;		// touch.trace=1: a log line per pen down/up (crumbs 44/45 count them anyway)
	};

DTotoroInput::DTotoroInput()
	: iDfc(&DTotoroInput::PollDfc, this, Kern::DfcQue0(), 2)
	{
	}

// A pen sample in panel pixels: a raw event, or with exyin a FIFO entry in host screen
// units (0..0x7FFF over the portrait screen, which LCD.DLL draws at 1/2 scale in the
// panel's middle iPicW columns; touches on the side bars clamp to its edge).
void DTotoroInput::Pen(TRawEvent::TType aType, TInt aX, TInt aY)
	{
	if (!iExyin)
		{
		TRawEvent e;
		e.Set(aType, aX, aY);
		Event(e);
		return;
		}
	TInt hx = ((aX - iPicX) * 0x8000 + iPicW / 2) / iPicW;
	TInt hy = (aY * 0x8000 + KLcdHeight / 2) / KLcdHeight;
	TUint flags = aType == TRawEvent::EButton1Down ? 1 : aType == TRawEvent::EButton1Up ? 2 : 4;
	TotoroPointerPush(hx, hy, flags);
	}

void DTotoroInput::Event(const TRawEvent& aEvent)
	{
	Kern::AddEvent(aEvent);
	}

// Hardware escape chord for untimed sessions: hold VolUp + VolDown + Home for ~1.5 s
// to reboot cleanly back to CWM with the scratch-RAM log ring intact (no battery pull).
const TUint32 KRebootChordMask = (1u << 0) | (1u << 8) | (1u << 16);
const TInt KRebootChordPolls = 75;		// ~1.5 s at 20 ms/poll

// ---- hang dump (2026-11-19): who waits on whom, printed by the reboot chord before the restart --------
// For a phone that hangs idle (Switch off: 92 % idle, no modem traffic) the 8 KB log ring shows nothing
// of the user side. The chord walks the kernel's session and thread containers and prints, cheapest
// first (the ring keeps the newest lines, so the most decisive come last):
//   HD A client>server fN   async request of a shutdown actor (SysAp, sysstart, akncapserver), accepted
//   HD W thread state obj   thread waiting on a semaphore / mutex / condition variable
//   HD Q client>server fN   message delivered but not yet received: the server's thread is stuck
//   HD S client>server fN   synchronous call accepted but not completed: the client is blocked on it
// Runs on DfcThread0 (thread context: the container mutexes may be waited on). Debug aid only.
#define iMState iWaitLink.iSpare1		// as the kernel's own sipc.cpp
const TInt KHangDumpMax = 30;			// lines per category
const TInt KHangMsgsPerSession = 8;

static TBuf8<0x100> HangName;			// DfcThread0 only: kept off its small stack
static TBuf8<0x100> HangLine;

static void HangAppend(TDes8& aBuf, DObject* aObj)
	{
	if (!aObj)
		{
		if (aBuf.Length() < aBuf.MaxLength())
			aBuf.Append('-');
		return;
		}
	HangName.Zero();
	aObj->TraceAppendName(HangName, ETrue);
	TInt b = HangName.Locate('[');		// "SysAp[100058f3]0001" -> "SysAp"
	if (b >= 0)
		HangName.SetLength(b);
	aBuf.Append(HangName.Left(aBuf.MaxLength() - aBuf.Length()));
	}

static void HangAppendThread(TDes8& aBuf, DThread* aThread)
	{
	if (aThread)
		{
		HangAppend(aBuf, aThread->iOwningProcess);
		if (aBuf.Length() + 2 <= aBuf.MaxLength())
			aBuf.Append(_L8("::"));
		}
	HangAppend(aBuf, aThread);
	}

static TBool HangActor(const TDesC8& aClient)
	{
	return aClient.Find(_L8("SysAp")) >= 0 || aClient.Find(_L8("sysstart")) >= 0	// names as the IPC trace
		|| aClient.Find(_L8("akncap")) >= 0;										// shows them (no FindF here)
	}

struct SHangMsg
	{
	DThread* iClient;
	TInt iFunction;
	TUint8 iType;
	TUint8 iState;		// 'Q' delivered, 'A' accepted
	};

const TInt KHangStuckMax = 4;
static DServer* HangStuck[KHangStuckMax];	// servers with queued (unreceived) messages, from the Q pass
static TInt HangStuckCount;

static void HangDumpSessions(DObjectCon& aCon, TUint8 aMode)
	{
	TInt shown = 0, total = 0;
	SHangMsg m[KHangMsgsPerSession];
	aCon.Wait();
	for (TInt i = 0; i < aCon.Count(); i++)
		{
		DSession* s = (DSession*)aCon[i];
		if (!s)
			continue;
		TInt n = 0;
		NKern::LockSystem();
		DServer* svr = s->iServer;
		SDblQueLink* anchor = &s->iMsgQ.iA;
		TInt guard = 64;
		for (SDblQueLink* l = anchor->iNext; l && l != anchor && n < KHangMsgsPerSession && --guard; l = l->iNext)
			{
			RMessageK* k = _LOFF(l, RMessageK, iSessionLink);
			TUint8 st = k->IsAccepted() ? 'A' : k->IsDelivered() ? 'Q' : 0;
			if (!st)
				continue;
			m[n].iClient = k->iClient;
			m[n].iFunction = k->iFunction;
			m[n].iType = k->iMsgType;
			m[n].iState = st;
			n++;
			}
		NKern::UnlockSystem();
		for (TInt j = 0; j < n; j++)
			{
			total++;
			const SHangMsg& x = m[j];
			TBool show = aMode == 'Q' ? x.iState == 'Q'
					   : aMode == 'S' ? x.iState == 'A' && x.iType == RMessageK::ESync
					   : x.iState == 'A' && x.iType != RMessageK::ESync;
			if (show && aMode == 'Q' && svr)
				{
				TInt k = 0;
				while (k < HangStuckCount && HangStuck[k] != svr)
					k++;
				if (k == HangStuckCount && HangStuckCount < KHangStuckMax)
					HangStuck[HangStuckCount++] = svr;
				}
			if (!show || shown >= (aMode == 'A' ? 8 : KHangDumpMax))	// A: mostly idle notifications
				continue;
			HangLine.Zero();
			HangAppendThread(HangLine, x.iClient);
			if (aMode == 'A' && !HangActor(HangLine))
				continue;
			if (HangLine.Length() < HangLine.MaxLength())
				HangLine.Append('>');
			HangAppend(HangLine, svr);
			Kern::Printf("HD %c %S f%d", aMode, &HangLine, x.iFunction);
			shown++;
			}
		}
	aCon.Signal();
	Kern::Printf("HD %c: %d shown, %d outstanding", aMode, shown, total);
	}

static void HangDumpThreads(DObjectCon& aCon)
	{
	TInt shown = 0, waiting = 0;
	aCon.Wait();
	for (TInt i = 0; i < aCon.Count(); i++)
		{
		DThread* t = (DThread*)aCon[i];
		if (!t)
			continue;
		TUint8 st = t->iMState;
		if (st < DThread::EWaitSemaphore || st > DThread::EWaitCondVarSuspended || st == DThread::EHoldMutexPending)
			continue;
		waiting++;
		if (shown >= KHangDumpMax)
			continue;
		HangLine.Zero();
		HangAppendThread(HangLine, t);
		if (HangLine.Length() < HangLine.MaxLength())
			HangLine.Append(' ');
		HangAppend(HangLine, (DObject*)t->iWaitObj);
		Kern::Printf("HD W %S st%d", &HangLine, st);
		shown++;
		}
	aCon.Signal();
	Kern::Printf("HD W: %d shown, %d waiting", shown, waiting);
	}

// A stuck server (messages queued, never received): what its thread is in, and every request its
// process has outstanding with other servers (the next link of the chain).
//   HD O server thread mM nN    m: DThread::iMState, n: nanokernel state (2 = waiting on its request
//                               semaphore, i.e. User::WaitForRequest / an active scheduler; 3 sleep; 4 blocked)
//   HD O client>server fN Q|A   a request of that process: Q not yet received, A received, not completed
static void HangDumpContext(DThread* aThread);

static void HangDumpOwner(DObjectCon& aCon, DServer* aSvr)
	{
	DThread* owner = aSvr->iOwningThread;
	HangLine.Zero();
	HangAppend(HangLine, aSvr);
	if (HangLine.Length() < HangLine.MaxLength())
		HangLine.Append(' ');
	HangAppendThread(HangLine, owner);
	Kern::Printf("HD O %S m%d n%d", &HangLine, owner ? owner->iWaitLink.iSpare1 : -1,
				 owner ? owner->iNThread.iSpare1 : -1);
	if (!owner)
		return;
	HangDumpContext(owner);
	DProcess* proc = owner->iOwningProcess;
	TInt shown = 0;
	SHangMsg m[KHangMsgsPerSession];
	aCon.Wait();
	for (TInt i = 0; i < aCon.Count() && shown < KHangDumpMax; i++)
		{
		DSession* s = (DSession*)aCon[i];
		if (!s)
			continue;
		TInt n = 0;
		NKern::LockSystem();
		DServer* svr = s->iServer;
		SDblQueLink* anchor = &s->iMsgQ.iA;
		TInt guard = 64;
		for (SDblQueLink* l = anchor->iNext; l && l != anchor && n < KHangMsgsPerSession && --guard; l = l->iNext)
			{
			RMessageK* k = _LOFF(l, RMessageK, iSessionLink);
			TUint8 st = k->IsAccepted() ? 'A' : k->IsDelivered() ? 'Q' : 0;
			if (!st || !k->iClient || k->iClient->iOwningProcess != proc)
				continue;
			m[n].iClient = k->iClient;
			m[n].iFunction = k->iFunction;
			m[n].iType = k->iMsgType;
			m[n].iState = st;
			n++;
			}
		NKern::UnlockSystem();
		for (TInt j = 0; j < n && shown < KHangDumpMax; j++)
			{
			HangLine.Zero();
			HangAppendThread(HangLine, m[j].iClient);
			if (HangLine.Length() < HangLine.MaxLength())
				HangLine.Append('>');
			HangAppend(HangLine, svr);
			Kern::Printf("HD O %S f%d %c%s", &HangLine, m[j].iFunction, m[j].iState,
						 m[j].iType == RMessageK::ESync ? " sync" : "");
			shown++;
			}
		}
	aCon.Signal();
	Kern::Printf("HD O: %d requests of that process", shown);
	}

// Where a stuck server thread sits in its own code: the user registers saved at its last exec call, and
// every word of its user stack that points into a loaded module (return addresses, newest first).
//   HD P pc=module+off lr=module+off sp=ADDR
//   HD P sp+OFF module+off
static TBool HangCodeName(TDes8& aBuf, TUint32 aAddr, DProcess* aProc)
	{
	DCodeSeg* seg = Kern::CodeSegFromAddress(aAddr, aProc);		// caller holds Kern::AccessCode()
	if (!seg)
		return EFalse;
	TInt room = aBuf.MaxLength() - aBuf.Length() - 10;			// "+" and up to 8 hex digits
	if (room <= 0)
		return ETrue;
	aBuf.Append(seg->iRootName.Left(room));
	aBuf.Append('+');
	aBuf.AppendNum(aAddr - seg->iRunAddress, EHex);
	return ETrue;
	}

static TUint32 HangStack[96];

static void HangDumpContext(DThread* aThread)
	{
	TUint32 regs[32];
	memclr(regs, sizeof(regs));
	TUint32 avail = 0;
	NKern::ThreadGetUserContext(&aThread->iNThread, regs, avail);	// TArmRegSet: R0..R15, flags, DACR
	TUint32 sp = regs[13], lr = regs[14], pc = regs[15];
	DProcess* proc = aThread->iOwningProcess;
	Kern::AccessCode();
	HangLine.Zero();
	HangLine.Append(_L8("pc="));
	if (!HangCodeName(HangLine, pc, proc))
		HangLine.AppendNumFixedWidth(pc, EHex, 8);
	HangLine.Append(_L8(" lr="));
	if (!HangCodeName(HangLine, lr, proc))
		HangLine.AppendNumFixedWidth(lr, EHex, 8);
	Kern::EndAccessCode();
	Kern::Printf("HD P %S sp=%08x mask=%x", &HangLine, sp, avail);
	if (!(avail & (1u << 13)) || !sp)
		return;
	TInt r = Kern::ThreadRawRead(aThread, (const TAny*)sp, HangStack, sizeof(HangStack));
	if (r != KErrNone)
		{
		Kern::Printf("HD P stack read %d", r);
		return;
		}
	// XIP ROM code (0x80000000..) has no DCodeSeg to name it: those words are printed raw, for
	// qembian's tools/syb_sym.py addr (the firmware's ROM keeps its own addresses in the hybrid)
	TInt shown = 0;
	Kern::AccessCode();
	for (TInt i = 0; i < (TInt)(sizeof(HangStack) / 4) && shown < 24; i++)
		{
		TUint32 w = HangStack[i];
		TBool rom = w >= 0x80000000u && w < 0x83000000u;
		TBool ramcode = w >= 0x70000000u && w < 0x80000000u;
		if (!rom && !ramcode)
			continue;
		HangLine.Zero();
		if (!HangCodeName(HangLine, w, proc))
			{
			HangLine.Append(rom ? _L8("rom ") : _L8("code "));
			HangLine.AppendNumFixedWidth(w, EHex, 8);
			}
		Kern::EndAccessCode();
		Kern::Printf("HD P sp+%03x %S", i * 4, &HangLine);
		Kern::AccessCode();
		shown++;
		}
	Kern::EndAccessCode();
	}

static void HangDump()
	{
	DObjectCon* const* cons = Kern::Containers();
	Kern::Printf("HD: hang dump (A actor async, W waits, Q queued, O stuck server, S sync)");
	HangStuckCount = 0;
	HangDumpSessions(*cons[ESession], 'A');
	HangDumpThreads(*cons[EThread]);
	HangDumpSessions(*cons[ESession], 'Q');
	for (TInt i = 0; i < HangStuckCount; i++)
		HangDumpOwner(*cons[ESession], HangStuck[i]);
	HangDumpSessions(*cons[ESession], 'S');
	}
#undef iMState

void DTotoroInput::PollKeys()
	{
	TUint32 pressed = ~Reg32(KHwBaseGpio + KHoKeypadKpssr0);
	if ((pressed & KRebootChordMask) == KRebootChordMask)
		{
		if (++iChordPolls == KRebootChordPolls)
			{
			HangDump();
			TotoroBtReport();		// after the dump: the last lines before the restart
			TotoroWifiReport();
			Kern::Printf("totoro: reboot chord (VolUp+VolDown+Home) -> recovery");
			Kern::Restart(0);
			}
		}
	else
		iChordPolls = 0;
	for (TInt i = 0; i < KNumKeys; i++)
		{
		const SKey& k = KKeys[i];
		TBool now = (pressed & k.iBit) != 0, was = (iKeyState & k.iBit) != 0;
		if (now == was)
			continue;
		KeyPress(k.iScanCode, now, k.iName);
		if (now) iKeyState |= k.iBit; else iKeyState &= ~k.iBit;
		}
	}

// The power key (2026-11-18): a short press (released within KPowerLongTicks) is the 5800's lock switch,
// EStdKeyDeviceF (0xB3, switch.dll gpio 0x28): it toggles the keyguard, which S60 turns on by itself ~2
// minutes after boot and which no other key can open ("Use keyguard switch to unlock"; this was the
// "dialer freeze"). Held longer it is the 5800's power key, EStdKeyDevice2 (profile menu, switch off),
// pressed from that moment until the release.
const TInt KPowerLongTicks = 800;	// ~0.8 s

void DTotoroInput::KeyPress(TInt aScan, TBool aDown, const char* aName)
	{
	TRawEvent e;
	e.Set(aDown ? TRawEvent::EKeyDown : TRawEvent::EKeyUp, aScan);
	Event(e);
	VarCrumbInc(ECrumbKeyEvents);
	Kern::Printf("totoro key %s %s (scan 0x%x)", aName, aDown ? "down" : "up", aScan);
	// the 5800 keeps its volume to itself (no message carries it on this port): the side keys also drive the
	// variant's output gain, which follows the steps the app accepts (totoro_audio.cpp, audio.volkeys);
	// S60 still gets the keys. Down arms a step (+1 / -1), up (0) ends a hold.
	if (aScan == EStdKeyIncVolume || aScan == EStdKeyDecVolume)
		TotoroSndVolumeStep(!aDown ? 0 : aScan == EStdKeyIncVolume ? 1 : -1);
	}

void DTotoroInput::PollPower()
	{
	if (iPowerErrors > 20 || (++iPowerPolls % 3))	// every 3rd poll (~60 ms); give up on a bad bus
		return;
	TInt env2 = PmuRead(KPmuEnv2);
	if (env2 < 0)
		{
		if (++iPowerErrors > 20)
			{
			Kern::Printf("totoro power key: PMU reads failing, power key off");
			VarCrumb(KCrumbPower, 0xE0000000u | iPowerErrors);
			}
		return;
		}
	TInt bit = env2 & KEnv2PowerOnB;
	if (iPowerIdle < 0)
		{
		iPowerIdle = bit;					// whatever it reads now is "not pressed"
		VarCrumb(KCrumbPower, 0x10000000u | (TUint32)env2 << 16);
		Kern::Printf("totoro power key: PMU ENV2 %02x, idle level %d", env2, bit);
		return;
		}
	const TBool down = bit != iPowerIdle;
	const TUint32 now = NKern::TickCount();
	if (down && !iPowerDown)				// pressed: wait to see how long
		{
		iPowerDown = ETrue;
		iPowerLong = EFalse;
		iPowerDownTick = now;
		VarCrumb(KCrumbPower, 0x10000000u | (TUint32)env2 << 16 | (TUint32)(iPowerPolls & 0xFFFF));
		return;
		}
	if (down && !iPowerLong && now - iPowerDownTick >= (TUint32)KPowerLongTicks)
		{
		iPowerLong = ETrue;					// held: the 5800's power key from now on
		KeyPress(EStdKeyDevice2, ETrue, "Power");
		return;
		}
	if (!down && iPowerDown)
		{
		iPowerDown = EFalse;
		if (iPowerLong)
			KeyPress(EStdKeyDevice2, EFalse, "Power");
		else
			{
			KeyPress(EStdKeyDeviceF, ETrue, "Lock switch");		// short press: keyguard on/off
			KeyPress(EStdKeyDeviceF, EFalse, "Lock switch");
			}
		}
	}

void DTotoroInput::PollTouch()
	{
	TBool safetyRead = EFalse;
	if (iTouchGate && !iPenDown && !iTouchKeyDown)
		{
		if (!TouchIntPending())
			{
			if (++iTouchSafety < KTouchSafetyPolls)
				{
				++iTouchSkipped;
				return;
				}
			safetyRead = ETrue;
			}
		}
	iTouchSafety = 0;
	TUint8 b[KF760ReportLen];
	if (!F760ReadReport(b))
		{
		VarCrumbInc(ECrumbI2cErrors);
		return;
		}
	VarCrumbInc(ECrumbTouchReads);
	VarCrumb(ECrumbLastRaw01, b[0] | (b[1] << 8) | (b[2] << 16));

	if (safetyRead && ((b[1] & 0x0F) || ((b[0] & 0x0F) > 0 && (b[2] >> 4) >= 1)))
		{
		// a touch the data-ready line did not announce: the latch does not work as assumed
		++iTouchMissed;
		Kern::Printf("totoro touch: safety read found a touch without TSP_INT (%d)", iTouchMissed);
		if (iTouchMissed >= KTouchMissedMax)
			{
			iTouchGate = EFalse;
			Kern::Printf("totoro touch: gate off, reading every poll");
			}
		}

	if (b[1] & 0x0F)		// capacitive Menu/Back keys on the touch controller
		{
		TBool down = (b[1] & 0x10) != 0;
		// 5800 key map: Menu -> Call (EStdKeyYes), Back -> End (EStdKeyNo); the 5800's
		// softkeys are on its touch screen
		TInt code = (b[1] & 0x2) ? EStdKeyNo : EStdKeyYes;
		if (down != iTouchKeyDown)
			{
			TRawEvent e;
			e.Set(down ? TRawEvent::EKeyDown : TRawEvent::EKeyUp, down ? code : iTouchKeyCode);
			Event(e);
			VarCrumbInc(ECrumbKeyEvents);
			Kern::Printf("totoro touch-key %s %s", code == EStdKeyNo ? "Back (End)" : "Menu (Call)", down ? "down" : "up");
			iTouchKeyDown = down;
			iTouchKeyCode = code;
			}
		return;
		}

	TInt touches = b[0] & 0x0F;
	if (touches > 0 && (b[2] >> 4) >= 1)
		{
		TInt x = (b[3] << 8) | b[4], y = (b[5] << 8) | b[6];
		if (x >= KLcdWidth) x = KLcdWidth - 1;
		if (y >= KLcdHeight) y = KLcdHeight - 1;
		if (!iPenDown)
			{
			Pen(TRawEvent::EButton1Down, x, y);
			if (iTouchTrace)
				Kern::Printf("totoro touch down %d,%d", x, y);
			}
		else if (x != iX || y != iY)
			Pen(TRawEvent::EPointerMove, x, y);
		else
			return;
		VarCrumbInc(ECrumbTouchEvents);
		VarCrumb(ECrumbLastXY, (x << 16) | y);
		iPenDown = ETrue; iX = x; iY = y;
		}
	else if (iPenDown)
		{
		Pen(TRawEvent::EButton1Up, iX, iY);
		VarCrumbInc(ECrumbTouchEvents);
		if (iTouchTrace)
			Kern::Printf("totoro touch up %d,%d", iX, iY);
		iPenDown = EFalse;
		}
	}

void DTotoroInput::PollDfc(TAny* aPtr)
	{
	DTotoroInput& d = *(DTotoroInput*)aPtr;
	VarCrumbInc(ECrumbPolls);
	if (d.iTouchGate && ++d.iStatPolls >= 1500)		// ~30 s
		{
		Kern::Printf("totoro touch: gate on, F760 read on %d of %d polls, missed %d",
					 d.iStatPolls - (TInt)d.iTouchSkipped, d.iStatPolls, d.iTouchMissed);
		d.iStatPolls = 0;
		d.iTouchSkipped = 0;
		}
	d.PollKeys();
	d.PollPower();
	d.PollTouch();
	d.iTimer.OneShot(KPollTicks, d.iDfc);
	}

TInt DTotoroInput::HalFunction(TAny* /*aPtr*/, TInt aFunction, TAny* a1, TAny* /*a2*/)
	{
	switch (aFunction)
		{
		case EDigitiserHalXYInfo:
			{
			TDigitiserInfoV01Buf buf;
			TDigitiserInfoV01& info = buf();
			info.iDigitiserSize.iWidth = KLcdWidth;
			info.iDigitiserSize.iHeight = KLcdHeight;
			info.iOffsetToDisplay.iX = 0;
			info.iOffsetToDisplay.iY = 0;
			Kern::InfoCopy(*(TDes8*)a1, buf);
			return KErrNone;
			}
		case EDigitiserHalXYState:
			{
			TBool on = ETrue;
			kumemput32(a1, &on, sizeof(on));
			return KErrNone;
			}
		default:
			return KErrNotSupported;
		}
	}

TInt DTotoroInput::Create()
	{
	for (TInt i = ECrumbKeyEvents; i <= ECrumbPolls; i++)
		VarCrumb(i, 0);
	KeypadInit();
	TouchPowerEnsureOn();
	SdaHigh();
	SclHigh();
	iKeyState = 0;
	iChordPolls = 0;
	iPowerIdle = -1;
	iTouchGate = BoardConfigIntValue("touch.gate", 1) != 0;
	iTouchTrace = BoardConfigIntValue("touch.trace", 0) != 0;
	iTouchSafety = iTouchMissed = iStatPolls = 0;
	iTouchSkipped = 0;
	if (iTouchGate)
		TouchIntInit();
	// With the 5800 user side, qembian's exyin is the digitiser (it registers the HAL itself):
	// EINPUT then keeps the keys only.
	iExyin = BoardConfigIntValue("exyin.rotate", -1) >= 0;
	const TInt screenW = BoardConfigIntValue("lcd.width", 2 * KLcdWidth);
	iPicW = screenW / 2;
	if (screenW <= KLcdWidth || iPicW > KLcdWidth || BoardConfigIntValue("lcd.stretch", 1) != 0)
		iPicW = KLcdWidth;		// a 240x320 screen (1:1) or lcd.stretch (default): the panel's whole width
	iPicX = (KLcdWidth - iPicW) / 2;
	TInt r = iExyin ? KErrNone : Kern::AddHalEntry(EHalGroupDigitiser, &DTotoroInput::HalFunction, this);
	Kern::Printf("totoro input: keypad + F760 touch, poll %d ticks (HAL %d%s), touch gate %d", KPollTicks, r,
				 iExyin ? ", pen to exyin" : "", iTouchGate);
	iTimer.OneShot(KPollTicks, iDfc);
	return KErrNone;
	}

DECLARE_STANDARD_EXTENSION()
	{
	DTotoroInput* d = new DTotoroInput;
	return d ? d->Create() : KErrNoMemory;
	}
