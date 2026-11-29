// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): shared I2C1 bus + MAX8986 RTC & vibration motor.
//
// I2C1 controller at 0x088A0020 (Linux i2c-bcm1161.c; same page as WDT2 0x088A0010):
//   - Slave 0x08: MAX8986 PMU (ENV2 power key, ALDO9 touch_vcc, AUXLDO1 vib_vcc, battery)
//   - Slave 0x4D: MAX8986 Audio amp
//   - Slave 0x68: MAX8986 RTC (binary regs 0x10..0x16, commit via UPDATE1 0x04 |= 0x01)
//
// RTC (drivers/rtc/rtc-max8986.c):
//   0x10 SEC (0..59), 0x11 MIN (0..59), 0x12 HOUR (0..23, mask 0x3F),
//   0x13 DOW (1 << wday, 0=Sun..6=Sat), 0x14 MONTH (1..12), 0x15 YEAR (since 2000), 0x16 DOM (1..31).
//   Verified live on handset 2026-11-19: 0x10..0x16 = 15 19 56 10 0b 1a 13 (2026-11-19 22:25:21 UTC).
//
// Vibrator (board-totoro.c + bcom_vibrator.c + max8986-regulator.c):
//   MAX8986 AUXLDO1 ("vib_vcc", 3.3 V): AX1LDOCTRL (0xA8) = 0x15, AX1OPMODCTRL (0xA6): 0x22 ON / 0xAA OFF.
//   Driven by PN_ACCESSORY 0x1C 0x67 frames sniffed in totoro_modem.cpp, serialised on DfcQue0 with
//   an NTimer auto-off safety cap.

#include <syborg_priv.h>

// ---- BCM21553 I2C1 polled master ----------------------------------------
const TUint32 KI2c1 = KHwBaseWdt2 - 0x10 + 0x20;
enum
	{
	KI2cCs = 0x00, KI2cTim = 0x04, KI2cDat = 0x08, KI2cTout = 0x0C,
	KI2cRcm = 0x10, KI2cFcr = 0x1C, KI2cIer = 0x24, KI2cIsr = 0x28, KI2cClkEn = 0x2C
	};
const TUint KHoClkPwrHsbscEnable = 0x1B8;
const TUint8 KClkEnAutosense = 0x80;
const TUint8 KCsEn = 0x01, KCsStart = 0x02, KCsStop = 0x04, KCsRead = 0x06, KCsAck = 0x08,
	KCsScl = 0x40, KCsSda = 0x80, KCsCmdMask = 0x06;
const TUint8 KIsrBusy = 0x80, KIsrDone = 0x08, KIsrErr = 0x04, KIsrNoAck = 0x01;
const TInt KI2cSpin = 100000;

static TBool I2cIdle()
	{
	for (TInt i = 0; i < KI2cSpin; i++)
		if (!(Reg8(KI2c1 + KI2cIsr) & KIsrBusy))
			return ETrue;
	return EFalse;
	}

static TInt I2cCmd(TUint8 aCs, TBool aClearCmd)
	{
	if (!I2cIdle())
		return -1;
	SetReg8(KI2c1 + KI2cCs, aCs);
	TUint8 isr = 0;
	for (TInt i = 0; i < KI2cSpin && !(isr = Reg8(KI2c1 + KI2cIsr) & 0x0F); i++)
		{}
	SetReg8(KI2c1 + KI2cIsr, isr);
	if (aClearCmd)
		SetReg8(KI2c1 + KI2cCs, Reg8(KI2c1 + KI2cCs) & ~KCsCmdMask);
	return (isr & KIsrDone) && !(isr & KIsrErr) ? isr : -1;
	}

static TBool I2cOut(TUint8 aByte)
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

// Atomically read one byte from an I2C1 slave. Returns 0..255 or -1 on error.
extern "C" EXPORT_C TInt TotoroI2c1Read(TUint8 aAddr, TUint8 aReg)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	const TInt irq = NKern::DisableAllInterrupts();
	I2c1EnsureInit();
	TInt v = -1;
	if ((Reg8(KI2c1 + KI2cCs) & idle) == idle)
		{
		if (I2cCmd(idle | KCsStart, ETrue) >= 0 && I2cOut((TUint8)(aAddr << 1)) && I2cOut(aReg) &&
			I2cCmd(idle | KCsStart | KCsAck, ETrue) >= 0 && I2cOut((TUint8)((aAddr << 1) | 1)) &&
			I2cCmd(idle | KCsRead | KCsAck, ETrue) >= 0)
			v = Reg8(KI2c1 + KI2cDat);
		I2cCmd(idle | KCsStop, ETrue);
		}
	NKern::RestoreInterrupts(irq);
	return v;
	}

// Atomically write one byte to an I2C1 slave. Returns ETrue on ACK.
extern "C" EXPORT_C TBool TotoroI2c1Write(TUint8 aAddr, TUint8 aReg, TUint8 aVal)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	const TInt irq = NKern::DisableAllInterrupts();
	I2c1EnsureInit();
	TBool ok = EFalse;
	if ((Reg8(KI2c1 + KI2cCs) & idle) == idle)
		{
		ok = I2cCmd(idle | KCsStart, ETrue) >= 0 && I2cOut((TUint8)(aAddr << 1)) &&
			I2cOut(aReg) && I2cOut(aVal);
		I2cCmd(idle | KCsStop, ETrue);
		}
	NKern::RestoreInterrupts(irq);
	return ok;
	}

// ---- MAX8986 RTC (slave 0x68) -------------------------------------------
const TUint8 KRtcAddr = 0x68;
const TUint8 KRtcUpdate1 = 0x04;
const TUint8 KRtcSec = 0x10;
const TUint8 KRtcMin = 0x11;
const TUint8 KRtcHour = 0x12;
const TUint8 KRtcDow = 0x13;
const TUint8 KRtcMonth = 0x14;
const TUint8 KRtcYear = 0x15;
const TUint8 KRtcDom = 0x16;

static const TUint16 KDaysBeforeMonth[12] =
	{ 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
static const TUint8 KMonthDays[12] =
	{ 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

static inline TBool IsLeap2000(TInt aYear)
	{
	return (aYear & 3) == 0;		// exact for 2000..2099 (2000 is a leap year)
	}

static TInt DateToSec2000(TInt aYear, TInt aMon, TInt aDom, TInt aHour, TInt aMin, TInt aSec)
	{
	// leap years strictly before aYear in [0..aYear-1]
	TInt leaps = (aYear + 3) / 4;
	TInt days = aYear * 365 + leaps + KDaysBeforeMonth[aMon - 1] + (aDom - 1);
	if (aMon > 2 && IsLeap2000(aYear))
		++days;
	return days * 86400 + aHour * 3600 + aMin * 60 + aSec;
	}

static void Sec2000ToDate(TInt aSec, TInt& aYear, TInt& aMon, TInt& aDom, TInt& aWday,
						  TInt& aHour, TInt& aMin, TInt& aSecOut)
	{
	TInt days = aSec / 86400;
	TInt rem = aSec % 86400;
	aHour = rem / 3600;
	rem %= 3600;
	aMin = rem / 60;
	aSecOut = rem % 60;
	// 2000-01-01 was Saturday (6)
	aWday = (days + 6) % 7;
	TInt y = 0;
	while (y < 99)
		{
		TInt dy = IsLeap2000(y) ? 366 : 365;
		if (days < dy)
			break;
		days -= dy;
		++y;
		}
	aYear = y;
	TInt m = 0;
	while (m < 11)
		{
		TInt dm = KMonthDays[m] + (m == 1 && IsLeap2000(y) ? 1 : 0);
		if (days < dm)
			break;
		days -= dm;
		++m;
		}
	aMon = m + 1;
	aDom = days + 1;
	}

TInt TotoroRtcRead(TInt& aSecFrom2000)
	{
	if (!BoardConfigIntValue("rtc.enable", 1))
		return KErrNotSupported;
	TInt sec = -1, min = -1, hr = -1, mon = -1, yr = -1, dom = -1;
	for (TInt tries = 0; tries < 2; ++tries)
		{
		sec = TotoroI2c1Read(KRtcAddr, KRtcSec);
		min = TotoroI2c1Read(KRtcAddr, KRtcMin);
		hr  = TotoroI2c1Read(KRtcAddr, KRtcHour);
		mon = TotoroI2c1Read(KRtcAddr, KRtcMonth);
		yr  = TotoroI2c1Read(KRtcAddr, KRtcYear);
		dom = TotoroI2c1Read(KRtcAddr, KRtcDom);
		TInt sec2 = TotoroI2c1Read(KRtcAddr, KRtcSec);
		if (sec < 0 || min < 0 || hr < 0 || mon < 0 || yr < 0 || dom < 0 || sec2 < 0)
			return KErrNotSupported;
		if (sec == sec2)
			break;
		}
	hr &= 0x3F;
	if (yr > 99 || mon < 1 || mon > 12 || dom < 1 || dom > 31 || hr > 23 || min > 59 || sec > 59)
		return KErrNotSupported;
	aSecFrom2000 = DateToSec2000(yr, mon, dom, hr, min, sec);
	Kern::Printf("totoro RTC: 20%02d-%02d-%02d %02d:%02d:%02d (%d s)", yr, mon, dom, hr, min, sec, aSecFrom2000);
	return KErrNone;
	}

TInt TotoroRtcWrite(TInt aSecFrom2000)
	{
	if (!BoardConfigIntValue("rtc.enable", 1))
		return KErrNone;
	if (aSecFrom2000 < 0)
		return KErrArgument;
	TInt yr, mon, dom, wday, hr, min, sec;
	Sec2000ToDate(aSecFrom2000, yr, mon, dom, wday, hr, min, sec);
	TBool ok = TotoroI2c1Write(KRtcAddr, KRtcSec, (TUint8)sec) &&
		TotoroI2c1Write(KRtcAddr, KRtcMin, (TUint8)min) &&
		TotoroI2c1Write(KRtcAddr, KRtcHour, (TUint8)hr) &&
		TotoroI2c1Write(KRtcAddr, KRtcDow, (TUint8)(1u << wday)) &&
		TotoroI2c1Write(KRtcAddr, KRtcMonth, (TUint8)mon) &&
		TotoroI2c1Write(KRtcAddr, KRtcYear, (TUint8)yr) &&
		TotoroI2c1Write(KRtcAddr, KRtcDom, (TUint8)dom);
	if (ok)
		{
		TInt u1 = TotoroI2c1Read(KRtcAddr, KRtcUpdate1);
		if (u1 >= 0)
			ok = TotoroI2c1Write(KRtcAddr, KRtcUpdate1, (TUint8)(u1 | 0x01));
		}
	Kern::Printf("totoro RTC: set 20%02d-%02d-%02d %02d:%02d:%02d (%s)", yr, mon, dom, hr, min, sec,
				 ok ? "ok" : "err");
	return ok ? KErrNone : KErrGeneral;
	}

// ---- MAX8986 AUXLDO1 vibration motor (slave 0x08) -----------------------
const TUint8 KPmuAddr = 0x08;

// ---- MAX8986 SIMLDO: the SIM card's supply, switched for the modem CPU (totoro_cp.cpp, PMU_ActivateSIM) ----
// Op mode SIMOPMODCTRL 0x20 (2 bits per PC2/PC1 state: 00 on, 01 low power, 10 off); Linux's board default 0x11
// (on, low power in deep sleep), found live under CWM. Voltage: A4_SIM_LDOCTRL 0xB8 bits 7:6 (00 3.0 V, 01 2.5 V,
// 10 3.1 V, 11 1.8 V; bits 5:0 belong to ALDO4); 0xD0 (1.8 V) under CWM.
const TUint8 KPmuSimOpMod = 0x20, KPmuSimLdoCtrl = 0xB8;
const TUint8 KSimOpOn = 0x11, KSimOpOff = 0xAA;
static TInt SimLastVolt = -1, SimLastOk = -1;

// aVolt is the modem's PMU_SIMVolt_t: 0 3.0 V, 1 2.5 V, 2 off, 3 1.8 V. ETrue when the PMU took it.
TBool TotoroPmuSimLdo(TInt aVolt)
	{
	static const TInt KBits[4] = { 0, 1, -1, 3 };
	TBool ok = EFalse;
	if (aVolt == 2)
		ok = TotoroI2c1Write(KPmuAddr, KPmuSimOpMod, KSimOpOff);
	else if (aVolt >= 0 && aVolt <= 3)
		{
		const TInt v = TotoroI2c1Read(KPmuAddr, KPmuSimLdoCtrl);
		ok = v >= 0 && TotoroI2c1Write(KPmuAddr, KPmuSimLdoCtrl, (TUint8)((v & 0x3F) | (KBits[aVolt] << 6))) &&
			 TotoroI2c1Write(KPmuAddr, KPmuSimOpMod, KSimOpOn);
		}
	SimLastVolt = aVolt;
	SimLastOk = ok;
	return ok;
	}

// ETrue when SIMLDO is on in normal mode (PC2PC1 = 01 field, bits 3:2, is 00)
TBool TotoroPmuSimLdoOn()
	{
	const TInt v = TotoroI2c1Read(KPmuAddr, KPmuSimOpMod);
	return v >= 0 && ((v >> 2) & 3) == 0;
	}

// op mode, voltage register, the modem's last request
void TotoroPmuSimReport(TInt& aOpMod, TInt& aLdoCtrl, TInt& aLastVolt, TInt& aLastOk)
	{
	aOpMod = TotoroI2c1Read(KPmuAddr, KPmuSimOpMod);
	aLdoCtrl = TotoroI2c1Read(KPmuAddr, KPmuSimLdoCtrl);
	aLastVolt = SimLastVolt;
	aLastOk = SimLastOk;
	}
const TUint8 KPmuAx1OpMod = 0xA6;		// MAX8986_PM_REG_AX1OPMODCTRL
const TUint8 KPmuAx1LdoCtrl = 0xA8;		// MAX8986_PM_REG_AX1LDOCTRL
const TUint8 KAx1Volt33 = 0x15;			// 3.3 V (aldo7_vol table: 1.2 + 0x15 * 0.1 V)
const TUint8 KAx1On = 0x22;				// active ON (00), DSM OFF (10)
const TUint8 KAx1Off = 0xAA;			// OFF in all modes (10_10_10_10)

static TBool VibEnabled = ETrue;
static TBool VibVoltInit = EFalse;
static TBool VibHwOn = EFalse;
static volatile TBool VibWantOn = EFalse;
static volatile TInt VibWantMs = 0;
static TDfc* VibDfc = NULL;
static NTimer* VibTimer = NULL;

static void VibOffTimerFn(TAny*)		// timer IDFC
	{
	VibWantOn = EFalse;
	VibWantMs = 0;
	if (VibDfc)
		VibDfc->Add();
	}

static void VibDfcFn(TAny*)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	const TBool want = VibWantOn;
	const TInt ms = VibWantMs;
	NKern::RestoreInterrupts(irq);
	if (!VibEnabled)
		return;
	if (want)
		{
		if (!VibVoltInit)
			{
			TotoroI2c1Write(KPmuAddr, KPmuAx1LdoCtrl, KAx1Volt33);
			VibVoltInit = ETrue;
			}
		if (!VibHwOn)
			{
			TotoroI2c1Write(KPmuAddr, KPmuAx1OpMod, KAx1On);
			VibHwOn = ETrue;
			}
		if (VibTimer && ms > 0)
			{
			TInt ticks = NKern::TimerTicks(ms);
			if (ticks < 1)
				ticks = 1;
			VibTimer->Cancel();
			VibTimer->OneShot(ticks);
			}
		}
	else
		{
		if (VibTimer)
			VibTimer->Cancel();
		if (VibHwOn)
			{
			TotoroI2c1Write(KPmuAddr, KPmuAx1OpMod, KAx1Off);
			VibHwOn = EFalse;
			}
		}
	}

void TotoroVibraInit()
	{
	VibEnabled = BoardConfigIntValue("vibra.enable", 1) != 0;
	VibDfc = new TDfc(VibDfcFn, NULL, Kern::DfcQue0(), 5);
	VibTimer = new NTimer(VibOffTimerFn, NULL);
	Kern::Printf("totoro vibra: MAX8986 AUXLDO1 (%s)", VibEnabled ? "on" : "disabled");
	}

// Safe from any thread / DFC / interrupt-masked context (only sets flags and queues DfcQue0).
void TotoroVibraSet(TBool aOn, TInt aMaxMs)
	{
	if (!VibEnabled || !VibDfc)
		return;
	const TInt irq = NKern::DisableAllInterrupts();
	VibWantOn = aOn;
	VibWantMs = aOn ? aMaxMs : 0;
	NKern::RestoreInterrupts(irq);
	VibDfc->Enque();
	}

// ---- Battery & charger: BCM21553 AUXADC ch 3 + MAX8986 ENV1 (0x4C) ------
// AUXADC is at 0x08830020 (same 4 KB page as GPT 0x08830100, already mapped).
// board-totoro.c: readmask=0x3FF, croff=0, rdoff=8, ready=(1<<15), start=(1<<3).
// Calibration (board-totoro.c): 3400 mV = 0x2BF (703), 4200 mV = 0x364 (868).
// Verified live on handset 2026-11-19: ch 3 = 0x358 (856 -> 4142 mV, Linux capacity 89%).
const TUint32 KAuxAdc = KHwBaseGpt - 0x100 + 0x20;
const TUint KHoClkPwrAnalogPhases = 0x140;
const TUint32 KAuxAdcClkBit = 1u << 4;		// AUXADC_DAC_REF_CLK (inverted: 0 = enabled)
const TInt KBattAdcEmpty = 0x2BF;			// 703 -> 3400 mV
const TInt KBattAdcFull = 0x364;			// 868 -> 4200 mV
const TUint8 KPmuEnv1 = 0x4C;
const TUint8 KEnv1Cgpd = 1u << 1;			// charger present
const TUint8 KEnv1Cgmbc = 1u << 7;			// charging active

static TBool BattEnabled = ETrue;
static TUint8 BattLastBars = 0;
static TUint8 BattLastChg = 0;
static TInt BattLastMv = 0;
static TDfc* BattDfc = NULL;
static NTimer* BattTimer = NULL;

// A conversion: AuxAdcStart, then ~10 ms later AuxAdcFinish. The ready bit (15) stays set from
// the previous conversion even when CR == 0, so the wait is by time, as Linux bcm_auxadc.c
// (10 * HZ / 1000). The periodic sample waits on an NTimer between the steps instead of
// sleeping, so DfcQue0 (LCD pushes, EINPUT, audio, backlight) is never held for those 20 ms.
static void AuxAdcStart(TInt aCh)
	{
	// Ensure AUXADC reference clock is enabled (bit 4 clear in CLKPWR + 0x140)
	TUint32 clk = Reg32(KHwBaseClkPwr + KHoClkPwrAnalogPhases);
	if (clk & KAuxAdcClkBit)
		SetReg32(KHwBaseClkPwr + KHoClkPwrAnalogPhases, clk & ~KAuxAdcClkBit);
	SetReg32(KAuxAdc + 0x00, 0);
	SetReg32(KAuxAdc + 0x00, (TUint32)(aCh & 7) | 0x08u);
	}

static TInt AuxAdcFinish()
	{
	TInt val = -1;
	TUint32 r = Reg32(KAuxAdc + 0x08);
	if (r & 0x8000u)
		val = (TInt)(r & 0x3FFu);
	SetReg32(KAuxAdc + 0x00, 0);
	return val;
	}

// boot only (extension init): busy-waits
static TInt AuxAdcReadOnceBlocking(TInt aCh)
	{
	AuxAdcStart(aCh);
	Kern::NanoWait(10000000);
	return AuxAdcFinish();
	}

static TInt AdcAverage(TInt a, TInt b)
	{
	if (a < 0)
		return b;
	if (b < 0)
		return a;
	return (a + b) / 2;
	}

static void BattSample(TBool aAlwaysLog, TInt adc)
	{
	if (!BattEnabled)
		return;
	TInt mv = 3800;
	TUint8 bars = 7;
	if (adc >= 0)
		{
		mv = 3400 + ((adc - KBattAdcEmpty) * 800) / (KBattAdcFull - KBattAdcEmpty);
		if (mv < 3300)
			mv = 3300;
		if (mv > 4350)
			mv = 4350;
		// 7 Nokia battery bars across 3450..4150 mV (~100 mV per bar), with 20 mV hysteresis
		TInt b = 1 + ((mv - 3450) * 7) / 700;
		if (b < 1)
			b = 1;
		if (b > 7)
			b = 7;
		if (BattLastBars > 0 && b != BattLastBars && mv > BattLastMv - 20 && mv < BattLastMv + 20)
			b = BattLastBars;
		bars = (TUint8)b;
		}
	TInt env1 = TotoroI2c1Read(KPmuAddr, KPmuEnv1);
	// Linux max8986-power.c checks MAX8986_ENV1_CGPD (bit 1): 2 = charging, 1 = discharging
	TUint8 chg = (env1 >= 0 && (env1 & KEnv1Cgpd)) ? 2 : 1;
	const TBool changed = (bars != BattLastBars || chg != BattLastChg);
	TotoroModemSetBattery(bars, chg, changed);
	if (aAlwaysLog || changed)
		{
		if (changed)
			BattLastMv = mv;
		BattLastBars = bars;
		BattLastChg = chg;
		Kern::Printf("totoro batt: %d mV (adc %d), %d/7 bars, chg %d (ENV1 0x%02x)",
					 mv, adc, bars, chg, env1 >= 0 ? env1 : 0);
		}
	}

static TInt BattTicks;
static TInt BattStep;		// 0: start conversion A; 1: read A, start B; 2: read B, sample
static TInt BattAdcA;
const TInt KBattConvMs = 11;	// >= 10 ms per conversion (one tick is 977 us)

static void BattTimerFn(TAny*)		// timer IDFC
	{
	if (BattDfc)
		BattDfc->Add();
	}

static void BattDfcFn(TAny*)
	{
	// every 5 s two conversions, ~11 ms apart, each step a short DFC; log every 30 s
	// (every 6th poll) or on any change
	TInt next = 5000;
	switch (BattStep)
		{
	case 0:
		AuxAdcStart(3);
		BattStep = 1;
		next = KBattConvMs;
		break;
	case 1:
		BattAdcA = AuxAdcFinish();
		AuxAdcStart(3);
		BattStep = 2;
		next = KBattConvMs;
		break;
	default:
		BattSample((++BattTicks % 6) == 0, AdcAverage(BattAdcA, AuxAdcFinish()));
		BattStep = 0;
		break;
		}
	if (BattTimer)
		BattTimer->OneShot(NKern::TimerTicks(next));
	}

void TotoroBattInit()
	{
	BattEnabled = BoardConfigIntValue("batt.enable", 1) != 0;
	if (!BattEnabled)
		return;
	const TInt a = AuxAdcReadOnceBlocking(3);
	BattSample(ETrue, AdcAverage(a, AuxAdcReadOnceBlocking(3)));
	BattDfc = new TDfc(BattDfcFn, NULL, Kern::DfcQue0(), 5);
	BattTimer = new NTimer(BattTimerFn, NULL);
	if (BattDfc && BattTimer)
		BattTimer->OneShot(NKern::TimerTicks(5000));
	}
