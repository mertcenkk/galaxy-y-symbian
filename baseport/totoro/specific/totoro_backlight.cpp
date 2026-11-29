// SPDX-License-Identifier: MIT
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
// Unlock dim (board config bl.unlockdim, default 1 = filter): at every unlock S60 sets the user's level and, 9 ms
// later, an explicit light-on at intensity 7 that HWRM ends 5.0 s later (handset 2026-11-26: D1, R30, R7, then
// R30 at +5000 ms). Not the light sensor (the 5800 has no als.ldd; no PN_LIGHT reply carries a reading); the
// requesting client is not identified yet. It comes at the unlock, not at the display-on: a key press can wake the
// display seconds earlier (owner 2026-11-26). So a request lower than the current one within KBlUnlockWindowMs of
// the previous accepted request is ignored (the pair is ~9 ms apart; 50 ms keeps a hand on the brightness slider
// out of the window). 0 (off) is always applied.
const TUint32 KBlUnlockWindowMs = 50;
static TBool BlUnlockFilter = ETrue;
static TUint32 BlLastReqMs;
static TUint32 BlIgnored;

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

static TInt BlMs()		// ms since boot, for the log (1024 ticks per second)
	{
	return (TInt)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	}

// Event history for the reboot chord ("BL R" lines): R = S60 request (%), D = display on/off (1/0),
// A = level applied (tune 0..26). The log ring loses these lines within seconds.
struct SBlEv { TUint32 iMs; TUint8 iKind; TUint8 iValue; };
const TInt KBlHist = 16;
static SBlEv BlHist[KBlHist];
static TUint32 BlCount;

static void BlRecord(TUint8 aKind, TInt aValue)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	SBlEv& e = BlHist[BlCount++ % KBlHist];
	e.iMs = (TUint32)BlMs();
	e.iKind = aKind;
	e.iValue = (TUint8)aValue;
	NKern::RestoreInterrupts(irq);
	}

void TotoroBacklightReport()
	{
	const TUint32 n = BlCount < (TUint32)KBlHist ? BlCount : (TUint32)KBlHist;
	Kern::Printf("BL R: %d events (R request %%, I ignored unlock dim %%, D display on/off, A applied level 0..26), now level %d, display %d, ignored %d",
				 BlCount, BlApplied, BlDisplayOn, BlIgnored);
	for (TUint32 j = BlCount - n; j < BlCount; j += 4)
		{
		SBlEv e[4];
		for (TInt i = 0; i < 4; i++)
			{
			if (j + i < BlCount)
				e[i] = BlHist[(j + i) % KBlHist];
			else
				{
				e[i].iMs = 0;
				e[i].iKind = '-';
				e[i].iValue = 0;
				}
			}
		Kern::Printf("BL R: %d %c%d | %d %c%d | %d %c%d | %d %c%d",
					 e[0].iMs, e[0].iKind, e[0].iValue, e[1].iMs, e[1].iKind, e[1].iValue,
					 e[2].iMs, e[2].iKind, e[2].iValue, e[3].iMs, e[3].iKind, e[3].iValue);
		}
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
		BlRecord('A', 0);
		Kern::Printf("totoro BL: off at %d ms", BlMs());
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
	BlRecord('A', aTune);
	Kern::Printf("totoro BL: level %d (%d pulses) at %d ms", aTune, pulses, BlMs());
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
	BlUnlockFilter = BoardConfigIntValue("bl.unlockdim", 1) != 0;
	BlDfc = new TDfc(BlDfcFn, NULL, Kern::DfcQue0(), 5);
	Kern::Printf("totoro BL: AAT1401 GPIO %d (%s)", KBlPin, BlEnabled ? "on" : "disabled");
	}

extern "C" EXPORT_C void TotoroBacklightSet(TInt aPercent)
	{
	if (aPercent < 0)
		aPercent = 0;
	if (aPercent > 100)
		aPercent = 100;
	TInt irq = NKern::DisableAllInterrupts();
	const TUint32 now = (TUint32)BlMs();
	const TUint32 since = now - BlLastReqMs;
	if (BlUnlockFilter && aPercent > 0 && BlRequested > 0 && aPercent < BlRequested && since < KBlUnlockWindowMs)
		{
		++BlIgnored;
		NKern::RestoreInterrupts(irq);
		BlRecord('I', aPercent);
		Kern::Printf("totoro BL: ignored %d%% %d ms after %d%% (unlock dim; bl.unlockdim=0 keeps it)", aPercent, since,
					 BlRequested);
		return;
		}
	BlRequested = aPercent;
	BlLastReqMs = now;
	NKern::RestoreInterrupts(irq);
	BlRecord('R', aPercent);
	Kern::Printf("totoro BL: request %d%% at %d ms", aPercent, BlMs());
	ScheduleUpdate();
	}

extern "C" EXPORT_C void TotoroBacklightDisplay(TBool aOn)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	BlDisplayOn = aOn;
	const TInt req = BlRequested;
	NKern::RestoreInterrupts(irq);
	BlRecord('D', aOn ? 1 : 0);
	Kern::Printf("totoro BL: display %s at %d ms (last request %d%%)", aOn ? "on" : "off", BlMs(), req);
	ScheduleUpdate();
	}
