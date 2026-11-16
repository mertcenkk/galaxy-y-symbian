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

// ---- keypad (bcm_keypad.c) ---------------------------------------------
const TUint32 KHoKeypadKpssr0 = 0x80 + 0x20;		// keypad block at GPIO page + 0x80

struct SKey { TUint32 iBit; TInt iScanCode; const char* iName; };
static const SKey KKeys[] =
	{
	{ 1u << 0,  EStdKeyIncVolume,    "VolUp" },		// row 0 col 0
	{ 1u << 8,  EStdKeyDecVolume,    "VolDown" },	// row 1 col 0
	{ 1u << 16, EStdKeyApplication0, "Home" },		// row 2 col 0
	{ 1u << 17, EStdKeyDevice0,      "Menu" },		// row 2 col 1
	{ 1u << 25, EStdKeyDevice1,      "Back" },		// row 3 col 1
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
	void PollTouch();
	void Event(const TRawEvent& aEvent);
	void Pen(TRawEvent::TType aType, TInt aX, TInt aY);
public:
	NTimer iTimer;
	TDfc iDfc;
	TUint32 iKeyState;
	TBool iPenDown;
	TInt iX, iY;
	TBool iTouchKeyDown;
	TInt iTouchKeyCode;
	TBool iExyin;		// qembian's exyin owns the digitiser (board config exyin.*)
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

void DTotoroInput::PollKeys()
	{
	TUint32 pressed = ~Reg32(KHwBaseGpio + KHoKeypadKpssr0);
	for (TInt i = 0; i < KNumKeys; i++)
		{
		const SKey& k = KKeys[i];
		TBool now = (pressed & k.iBit) != 0, was = (iKeyState & k.iBit) != 0;
		if (now == was)
			continue;
		TRawEvent e;
		e.Set(now ? TRawEvent::EKeyDown : TRawEvent::EKeyUp, k.iScanCode);
		Event(e);
		VarCrumbInc(ECrumbKeyEvents);
		Kern::Printf("totoro key %s %s (scan 0x%x)", k.iName, now ? "down" : "up", k.iScanCode);
		if (now) iKeyState |= k.iBit; else iKeyState &= ~k.iBit;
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
		TInt code = (b[1] & 0x2) ? EStdKeyDevice1 : EStdKeyDevice0;
		if (down != iTouchKeyDown)
			{
			TRawEvent e;
			e.Set(down ? TRawEvent::EKeyDown : TRawEvent::EKeyUp, down ? code : iTouchKeyCode);
			Event(e);
			VarCrumbInc(ECrumbKeyEvents);
			Kern::Printf("totoro touch-key %s %s", code == EStdKeyDevice1 ? "Back" : "Menu", down ? "down" : "up");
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
	SdaHigh();
	SclHigh();
	iKeyState = 0;
	// With the 5800 user side, qembian's exyin is the digitiser (it registers the HAL itself):
	// EINPUT then keeps the keys only.
	iExyin = BoardConfigIntValue("exyin.rotate", -1) >= 0;
	iPicW = BoardConfigIntValue("lcd.width", 2 * KLcdWidth) / 2;
	if (iPicW < 1 || iPicW > KLcdWidth)
		iPicW = KLcdWidth;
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
