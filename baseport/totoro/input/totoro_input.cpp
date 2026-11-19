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

// read one PMU register: START, addr+W, reg, RESTART, addr+R, data (NACK), STOP. -1 on error.
static TInt PmuRead(TUint8 aReg)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	I2c1EnsureInit();
	if ((Reg8(KI2c1 + KI2cCs) & idle) != idle)
		return -1;
	TInt v = -1;
	if (I2cCmd(idle | KCsStart, ETrue) >= 0 && I2cOut(KPmuAddr << 1) && I2cOut(aReg) &&
		I2cCmd(idle | KCsStart | KCsAck, ETrue) >= 0 && I2cOut((KPmuAddr << 1) | 1) &&
		I2cCmd(idle | KCsRead | KCsAck, ETrue) >= 0)
		v = Reg8(KI2c1 + KI2cDat);
	I2cCmd(idle | KCsStop, ETrue);
	return v;
	}

// write one PMU register (used only for ALDO9 touch_vcc on cold boot when read-check shows it OFF)
static TBool PmuWrite(TUint8 aReg, TUint8 aVal)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	I2c1EnsureInit();
	if ((Reg8(KI2c1 + KI2cCs) & idle) != idle)
		return EFalse;
	TBool ok = I2cCmd(idle | KCsStart, ETrue) >= 0 && I2cOut(KPmuAddr << 1) &&
		I2cOut(aReg) && I2cOut(aVal);
	I2cCmd(idle | KCsStop, ETrue);
	return ok;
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

void DTotoroInput::PollKeys()
	{
	TUint32 pressed = ~Reg32(KHwBaseGpio + KHoKeypadKpssr0);
	if ((pressed & KRebootChordMask) == KRebootChordMask)
		{
		if (++iChordPolls == KRebootChordPolls)
			{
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
	// the 5800 hands volume to its RAPIDO DSP (MdaifDriver ctl 10 lookups, not emulated): the side keys
	// also step the variant's output gain (S60 still gets the keys)
	if (aDown && (aScan == EStdKeyIncVolume || aScan == EStdKeyDecVolume))
		TotoroSndVolumeStep(aScan == EStdKeyIncVolume ? 1 : -1);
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
	TUint8 b[KF760ReportLen];
	if (!F760ReadReport(b))
		{
		VarCrumbInc(ECrumbI2cErrors);
		return;
		}
	VarCrumbInc(ECrumbTouchReads);
	VarCrumb(ECrumbLastRaw01, b[0] | (b[1] << 8) | (b[2] << 16));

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
		Kern::Printf("totoro touch up %d,%d", iX, iY);
		iPenDown = EFalse;
		}
	}

void DTotoroInput::PollDfc(TAny* aPtr)
	{
	DTotoroInput& d = *(DTotoroInput*)aPtr;
	VarCrumbInc(ECrumbPolls);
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
	// With the 5800 user side, qembian's exyin is the digitiser (it registers the HAL itself):
	// EINPUT then keeps the keys only.
	iExyin = BoardConfigIntValue("exyin.rotate", -1) >= 0;
	iPicW = BoardConfigIntValue("lcd.width", 2 * KLcdWidth) / 2;
	if (iPicW < 1 || iPicW > KLcdWidth || BoardConfigIntValue("lcd.stretch", 1) != 0)
		iPicW = KLcdWidth;		// lcd.stretch (default): LCD.DLL fills the panel's width
	iPicX = (KLcdWidth - iPicW) / 2;
	TInt r = iExyin ? KErrNone : Kern::AddHalEntry(EHalGroupDigitiser, &DTotoroInput::HalFunction, this);
	Kern::Printf("totoro input: keypad + F760 touch, poll %d ticks (HAL %d%s)", KPollTicks, r,
				 iExyin ? ", pen to exyin" : "");
	iTimer.OneShot(KPollTicks, iDfc);
	return KErrNone;
	}

DECLARE_STANDARD_EXTENSION()
	{
	DTotoroInput* d = new DTotoroInput;
	return d ? d->Create() : KErrNoMemory;
	}
