// totoro (Samsung GT-S5360, symbian-s5360): AAT1401 single-wire (S2C) LCD backlight driver.
// Linux arch/arm/mach-bcm215xx/board-totoro.c + drivers/video/backlight/aat1401_bl.c:
//   - Control pin: GPIO 17 (active-high S2C pulse train, output mode in IOTR1 bits 3:2, GPOR0 bit 17).
//   - OFF: drive LOW for >= 3 ms.
//   - ON (tune_level 2..26, MAX_BRIGHTNESS_IN_BLU = 33, pulses = 33 - tune_level = 7..31):
//     drive LOW 80 us, then N pulses (LOW 2 us, HIGH 2 us, ending HIGH), then hold HIGH 500 us.
//   - Fewer pulses = brighter (7 pulses = max, 31 pulses = dim).
//
// Updates are serialised on DfcQue0 so callers (LightDrv in SAServer's thread, LCD.DLL in DfcQue0)
// never race on GPIO 17 and never block on the 3 ms off-settle delay.
// Board config: bl.enable=0 disables hardware writes (default 1).

#include <syborg_priv.h>

const TInt KBlPin = 17;
const TUint KHoGpioIotr0 = 0x00;
const TUint KHoGpioGpor0 = 0x10;
const TInt KMaxBlu = 33;
const TInt KMinTune = 2;		// CONFIG_BACKLIGHT_TOTORO DIMMING_VALUE (31 pulses)
const TInt KMaxTune = 26;		// CONFIG_BACKLIGHT_TOTORO max (7 pulses)
const TInt KDefaultPercent = 50;	// tune_level 14 (~Linux dft_brightness 143)

static TBool BlEnabled = ETrue;
static TBool BlDisplayOn = ETrue;
static TInt BlRequested = -1;		// -1 = untouched since boot (keep bootloader brightness)
static TInt BlApplied = -1;		// last applied tune_level (0 = off, 2..26 = on, -1 = unknown)
static TDfc* BlDfc = NULL;

static void Gpio17Output(TBool aHigh)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	TUint32 gpor = Reg32(KHwBaseGpio + KHoGpioGpor0);
	if (aHigh)
		gpor |= (1u << KBlPin);
	else
		gpor &= ~(1u << KBlPin);
	SetReg32(KHwBaseGpio + KHoGpioGpor0, gpor);
	// IOTR1 (pin 17 -> offset +4, bits 3:2 = 10 output)
	const TUint iotrAddr = KHwBaseGpio + KHoGpioIotr0 + (KBlPin >> 4) * 4;
	const TUint shift = (KBlPin & 15) * 2;
	TUint32 iotr = (Reg32(iotrAddr) & ~(3u << shift)) | (2u << shift);
	SetReg32(iotrAddr, iotr);
	NKern::RestoreInterrupts(irq);
	}

static inline void Gpio17Raw(TBool aHigh)
	{
	TUint32 gpor = Reg32(KHwBaseGpio + KHoGpioGpor0);
	if (aHigh)
		gpor |= (1u << KBlPin);
	else
		gpor &= ~(1u << KBlPin);
	SetReg32(KHwBaseGpio + KHoGpioGpor0, gpor);
	}

static TInt PercentToTune(TInt aPercent)
	{
	if (aPercent <= 0)
		return 0;
	if (aPercent >= 100)
		return KMaxTune;
	return KMinTune + ((aPercent - 1) * (KMaxTune - KMinTune) + 49) / 99;
	}

static void ApplyLevel(TInt aTune)
	{
	if (!BlEnabled || aTune == BlApplied)
		return;
	if (aTune <= 0)
		{
		Gpio17Output(EFalse);
		NKern::Sleep(4);		// >= 3 ms low shuts down the AAT1401
		BlApplied = 0;
		Kern::Printf("totoro BL: off");
		return;
		}
	const TInt pulses = KMaxBlu - aTune;
	if (pulses <= 0)
		return;
	// Reset pulse (80 us low), then jitter-free S2C pulse train with IRQs masked (~28..124 us)
	Gpio17Output(EFalse);
	Kern::NanoWait(80000);
	const TInt irq = NKern::DisableAllInterrupts();
	for (TInt i = 0; i < pulses; ++i)
		{
		Kern::NanoWait(2000);
		Gpio17Raw(EFalse);
		Kern::NanoWait(2000);
		Gpio17Raw(ETrue);
		}
	NKern::RestoreInterrupts(irq);
	Kern::NanoWait(500000);		// 500 us latch
	BlApplied = aTune;
	Kern::Printf("totoro BL: level %d (%d pulses)", aTune, pulses);
	}

static void BlDfcFn(TAny*)
	{
	TInt wantPct = -1;
	const TInt irq = NKern::DisableAllInterrupts();
	if (!BlDisplayOn)
		wantPct = 0;
	else if (BlRequested >= 0)
		wantPct = BlRequested;
	else if (BlApplied == 0)
		wantPct = KDefaultPercent;	// waking from DisplayOff before LightDrv has set a level
	NKern::RestoreInterrupts(irq);
	if (wantPct >= 0)
		ApplyLevel(PercentToTune(wantPct));
	}

static void ScheduleUpdate()
	{
	if (BlDfc)
		BlDfc->Enque();
	}

void TotoroBacklightInit()
	{
	BlEnabled = BoardConfigIntValue("bl.enable", 1) != 0;
	BlDfc = new TDfc(BlDfcFn, NULL, Kern::DfcQue0(), 5);
	Kern::Printf("totoro BL: AAT1401 GPIO %d (%s)", KBlPin, BlEnabled ? "on" : "disabled");
	}

extern "C" EXPORT_C void TotoroBacklightSet(TInt aPercent)
	{
	if (aPercent < 0)
		aPercent = 0;
	if (aPercent > 100)
		aPercent = 100;
	const TInt irq = NKern::DisableAllInterrupts();
	BlRequested = aPercent;
	NKern::RestoreInterrupts(irq);
	ScheduleUpdate();
	}

extern "C" EXPORT_C void TotoroBacklightDisplay(TBool aOn)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	BlDisplayOn = aOn;
	NKern::RestoreInterrupts(irq);
	ScheduleUpdate();
	}
