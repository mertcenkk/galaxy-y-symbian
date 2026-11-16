// totoro (Samsung GT-S5360, symbian-s5360): audio bring-up test (board config audio.test=1).
// Plays two 1 kHz beeps through the loudspeaker, AP only (no DSP, no modem), as Linux's
// alsa_athena driver does for music and ringtones (drivers/staging/bcm21553/.../alsa_athena):
// the AUDVOC poly-ringer (PR) FIFO at 0x30800604 -> mixer DAC1 -> loudspeaker DAC (SYSCFG
// ANACR0) -> MAX8986 audio amplifier (I2C1, slave 0x4D: audio only; the 0x08 slave with the
// regulators is never written). Beep 1 with the PR compensation filter in FIR mode, beep 2 in
// IIR mode (Linux's), since the filter coefficients Linux loads from the modem's sysparms are
// unknown here. Every register it changes is logged before and after.
// Never touched: AMCR (voice), the AUDVOC/DSP resets (SYSCFG DSPCTRL), ANACR1/2, other CLKPWR bits.

#include <syborg_priv.h>

// ---- mappings (physical pages outside the bootstrap's I/O banks)
const TPhysAddr KAudvocPhys = 0x30800000;		// AHB_AUDIO_BASE_ADDR
const TPhysAddr KTl3rPhys = 0x30400000;			// AHB_TL3R
static DPlatChunkHw* AudChunk;
static DPlatChunkHw* Tl3rChunk;
static TLinAddr Aud, Tl3r;

// AUDVOC registers (byte offsets, *_R_OFFSET; 16-bit except the FIFO)
enum
	{
	KPiFifoData1 = 0x604,		// 32-bit: [15:0] L, [31:16] R
	KAprr = 0xF5E,				// analog power ramp
	KPolyAudMod = 0xF60,		// b14 DMA_EN, b13:10 rate, b2 PCOMPMOD (1 IIR), b0 PLYEN
	KPFifoCtrl = 0xF62,			// b15 clear out FIFO, b14:8 out threshold, b7 clear in FIFO, b6:0 in threshold
	KPiFifoSt = 0xF64,			// b10 OVF, b9 UDF, b8 THMET, b7:0 empty entries
	KPlrCh = 0xF66,
	KPlSlopGain = 0xF70,
	KPrSlopGain = 0xF72,
	KSdmDther = 0xFDE,
	KPeqCofAdd = 0xF88, KPeqCofData = 0xF8A,
	KPCompIirCofAdd = 0xF90, KPCompIirCofData = 0xF92,
	KMixerInputSel = 0xFF0,
	KMixerGainChSel = 0xFF2,
	KMixerGainAdjust = 0xFF4,
	KBiquadCfg = 0xFF6,
	KMpmAddr = 0xFFA, KMpmDataH = 0xFFC, KMpmDataL = 0xFFE
	};
const TInt KRate48k = 5;
const TInt KFifoFrames = 128;
// crumb word 54 (the modem self-test's): 0xA00000ss, ss = stage (1 start, 2 amp set up, 3 done),
// bit 8 amp I2C ok, bits 16..23 underflow polls of the last beep, bit 12 FIFO stuck
const TInt KCrumbAudio = 54;

static inline TUint16 A16(TUint aOff) { return *(volatile TUint16*)(Aud + aOff); }
static inline void SetA16(TUint aOff, TUint16 aV) { *(volatile TUint16*)(Aud + aOff) = aV; }

// SYSCFG / CLKPWR
const TUint KHoAnacr0 = 0x80;
const TUint KHoClkAnalogPhases = 0x140;			// invert-enable: bit 0 clear = DAC clock on
const TUint32 KAnacr0Bgtcsp = 0x1C0, KAnacr0ModeSell = 0x38000, KAnacr0DrvrSell = 0x2000,
	KAnacr0PgaCtrll = 0x0E000000;
const TUint32 KAnacr0PwrdnD2c = 1 << 0, KAnacr0PwrdnDacl = 1 << 1, KAnacr0PwrdnDacr = 1 << 2,
	KAnacr0PwrdnDrvl = 1 << 3, KAnacr0PwrdnDrvr = 1 << 4, KAnacr0PwrdnRef = 1 << 5;
const TUint32 KAnacr0ModeSelr = 0x1C0000, KAnacr0DrvrSelr = 0x4000, KAnacr0PgaCtrlr = 0x70000000;
// run 1 (left half only, mixer DAC1, amp INA2) was silent: the speaker is differential, so
// both halves of the speaker DAC are powered and both mixers fed; the amp mixes INA1+INA2

// ---- I2C1 (polled; as EINPUT's power key, Linux i2c-bcm1161.c)
const TUint32 KI2c1 = KHwBaseWdt2 - 0x10 + 0x20;
enum { KI2cCs = 0x00, KI2cDat = 0x08, KI2cIsr = 0x28, KI2cClkEn = 0x2C };
const TUint8 KCsEn = 0x01, KCsStart = 0x02, KCsStop = 0x04, KCsRead = 0x06, KCsAck = 0x08,
	KCsScl = 0x40, KCsSda = 0x80, KCsCmdMask = 0x06;
const TUint8 KIsrBusy = 0x80, KIsrDone = 0x08, KIsrErr = 0x04, KIsrNoAck = 0x01;
const TInt KI2cSpin = 100000;
const TUint8 KAmpAddr = 0x4D;					// MAX8986 audio amplifier slave

static TBool I2cIdle()
	{
	for (TInt i = 0; i < KI2cSpin; i++)
		if (!(Reg8(KI2c1 + KI2cIsr) & KIsrBusy))
			return ETrue;
	return EFalse;
	}

static TBool I2cCmd(TUint8 aCs)
	{
	if (!I2cIdle())
		return EFalse;
	SetReg8(KI2c1 + KI2cCs, aCs);
	TUint8 isr = 0;
	for (TInt i = 0; i < KI2cSpin && !(isr = Reg8(KI2c1 + KI2cIsr) & 0x0F); i++)
		{}
	SetReg8(KI2c1 + KI2cIsr, isr);
	SetReg8(KI2c1 + KI2cCs, Reg8(KI2c1 + KI2cCs) & ~KCsCmdMask);
	return (isr & KIsrDone) && !(isr & KIsrErr);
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

static void I2cPrepare()
	{
	if (!(Reg32(KHwBaseClkPwr + 0x1B8) & 1))
		SetReg32(KHwBaseClkPwr + 0x1B8, 1);
	if (Reg8(KI2c1 + KI2cClkEn) & 0x80)
		SetReg8(KI2c1 + KI2cClkEn, Reg8(KI2c1 + KI2cClkEn) & ~0x80);
	}

static TInt AmpRead(TUint8 aReg)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	I2cPrepare();
	TInt v = -1;
	if (I2cCmd(idle | KCsStart) && I2cOut(KAmpAddr << 1) && I2cOut(aReg) &&
		I2cCmd(idle | KCsStart | KCsAck) && I2cOut((KAmpAddr << 1) | 1) && I2cCmd(idle | KCsRead | KCsAck))
		v = Reg8(KI2c1 + KI2cDat);
	I2cCmd(idle | KCsStop);
	return v;
	}

static TBool AmpWrite(TUint8 aReg, TUint8 aValue)
	{
	const TUint8 idle = KCsSda | KCsScl | KCsEn;
	I2cPrepare();
	TBool ok = I2cCmd(idle | KCsStart) && I2cOut(KAmpAddr << 1) && I2cOut(aReg) && I2cOut(aValue);
	I2cCmd(idle | KCsStop);
	return ok;
	}

static void AmpDump(const char* aWhen)
	{
	TInt r[10];
	for (TInt i = 0; i < 10; i++)
		r[i] = AmpRead((TUint8)i);
	Kern::Printf("totoro audio: amp %s: %x %x %x %x %x %x %x %x %x %x", aWhen, r[0], r[1], r[2], r[3], r[4],
				 r[5], r[6], r[7], r[8], r[9]);
	}

static void AudDump(const char* aWhen)
	{
	Kern::Printf("totoro audio: %s: POLY %04x FIFOCTRL %04x FIFOST %04x PLRCH %04x SLOP %04x/%04x APRR %04x",
				 aWhen, A16(KPolyAudMod), A16(KPFifoCtrl), A16(KPiFifoSt), A16(KPlrCh), A16(KPlSlopGain),
				 A16(KPrSlopGain), A16(KAprr));
	Kern::Printf("totoro audio: %s: MIXSEL %04x MIXGAIN %04x BIQUAD %04x SDM %04x ANACR0 %08x ANACR10 %08x CLK140 %08x",
				 aWhen, A16(KMixerInputSel), A16(KMixerGainAdjust), A16(KBiquadCfg), A16(KSdmDther),
				 Reg32(KHwBaseSysCfg + KHoAnacr0), Reg32(KHwBaseSysCfg + 0xA8), Reg32(KHwBaseClkPwr + KHoClkAnalogPhases));
	}

// a quarter-amplitude 1 kHz sine at 48 kHz: 48 samples per period
static TInt16 Sine[48];
static void MakeSine()
	{
	static const TInt16 KQuarter[13] = { 0, 1069, 2120, 3135, 4096, 4987, 5793, 6500, 7094, 7568, 7913, 8125, 8192 };
	for (TInt i = 0; i < 48; i++)
		{
		TInt q = i % 24, v = q <= 12 ? KQuarter[q] : KQuarter[24 - q];
		Sine[i] = (TInt16)(i < 24 ? v : -v);
		}
	}

// aFrames stereo frames of the sine (aSilent: zeros), CPU-fed; returns underflows seen
static TInt Feed(TInt aFrames, TBool aSilent)
	{
	TInt sent = 0, underflows = 0, phase = 0;
	TUint32 t0 = TotoroPerfUs();
	while (sent < aFrames)
		{
		TUint16 st = A16(KPiFifoSt);
		if (st & 0x200)
			++underflows;
		TInt n = st & 0xFF;
		if (n > aFrames - sent)
			n = aFrames - sent;
		for (TInt i = 0; i < n; i++)
			{
			TUint16 s = aSilent ? 0 : (TUint16)Sine[phase];
			*(volatile TUint32*)(Aud + KPiFifoData1) = (TUint32)s << 16 | s;
			phase = (phase + 1) % 48;
			}
		sent += n;
		if (TotoroPerfUs() - t0 > 5000000)		// 5 s guard: the FIFO never drains
			{
			TUint32 c = KHwBaseScratch + KHoCrumb + 4 * KCrumbAudio;
			SetReg32(c, Reg32(c) | 0x1000);
			Kern::Printf("totoro audio: FIFO stuck after %d frames (FIFOST %04x)", sent, st);
			break;
			}
		}
	Kern::Printf("totoro audio: fed %d frames in %d us, %d underflow polls", sent, TotoroPerfUs() - t0, underflows);
	if (!aSilent)
		{
		TUint32 c = KHwBaseScratch + KHoCrumb + 4 * KCrumbAudio;
		SetReg32(c, (Reg32(c) & ~0x00FF0000u) | (TUint32)Min(underflows, 255) << 16);
		}
	return underflows;
	}

// a coefficient table behind an address/data port: Linux writes address 0 and then every
// word to the data port (auto-increment); a read after writing address i returns word i-1
static void TableDump(const char* aName, TUint aAddrReg, TUint aDataReg)
	{
	TUint16 v[26];
	for (TInt i = 0; i < 26; i++)
		{
		SetA16(aAddrReg, (TUint16)i);
		v[i] = A16(aDataReg);
		}
	Kern::Printf("totoro audio: %s: %x %x %x %x %x | %x %x %x %x %x | %x %x %x %x %x | %x %x %x %x %x | %x %x %x %x %x",
				 aName, v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15],
				 v[16], v[17], v[18], v[19], v[20], v[21], v[22], v[23], v[24], v[25]);
	}

// 5 sections of {0, 0, 0, 0, aUnity}: the identity filter Android had loaded (2026-11-16 capture)
static void TableLoadIdentity(TUint aAddrReg, TUint aDataReg, TUint16 aUnity)
	{
	SetA16(aAddrReg, 0);
	for (TInt i = 0; i < 25; i++)
		SetA16(aDataReg, (TUint16)((i % 5) == 4 ? aUnity : 0));
	}

static TBool MapPages()
	{
	NKern::ThreadEnterCS();
	TInt r = DPlatChunkHw::New(AudChunk, KAudvocPhys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
	if (r == KErrNone)
		r = DPlatChunkHw::New(Tl3rChunk, KTl3rPhys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
	NKern::ThreadLeaveCS();
	if (r != KErrNone)
		{
		Kern::Printf("totoro audio: map %d", r);
		return EFalse;
		}
	Aud = AudChunk->LinearAddress();
	Tl3r = Tl3rChunk->LinearAddress();
	return ETrue;
	}

static void Beep(TInt aPcompmod)
	{
	// PR path stopped, filter mode, FIFOs cleared, thresholds, primed with zeros, then 48 kHz + enable
	SetA16(KPolyAudMod, 0);
	SetA16(KPolyAudMod, (TUint16)(aPcompmod << 2));
	SetA16(KPFifoCtrl, 0x8000);
	SetA16(KPFifoCtrl, 0x0000);
	SetA16(KPFifoCtrl, 0x0080);
	SetA16(KPFifoCtrl, 0x0000);
	SetA16(KPFifoCtrl, 0x4041);
	for (TInt i = 0; i < KFifoFrames - 1; i++)
		*(volatile TUint32*)(Aud + KPiFifoData1) = 0;
	SetA16(KPolyAudMod, (TUint16)(KRate48k << 10 | aPcompmod << 2));
	SetA16(KPolyAudMod, (TUint16)(KRate48k << 10 | aPcompmod << 2 | 1));
	// the MPM gains (DGA) after PLYEN: turning the poly path off with the other paths off resets
	// them (CWM: 0x1FFF, probably full attenuation; Android plays with 0)
	for (TInt i = 0; i < 4; i++)
		{
		SetA16(KMpmAddr, (TUint16)i);
		Kern::Printf("totoro audio: MPM DGA %d was %04x %04x", i, A16(KMpmDataH), A16(KMpmDataL));
		SetA16(KMpmDataH, 0);
		SetA16(KMpmDataL, 0);
		}
	{
	TUint16 v[20];
	for (TInt i = 0; i < 20; i++)
		{
		SetA16(KMpmAddr, (TUint16)i);
		v[i] = A16(KMpmDataL);
		}
	Kern::Printf("totoro audio: MPM ALGC after: dga %x %x %x %x slope %x %x %x %x atk/dec %x %x %x %x %x %x %x %x %x %x %x %x",
				 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14],
				 v[15], v[16], v[17], v[18], v[19]);
	}
	SetA16(KPlSlopGain, 0x81FF);			// 0 dB (Android: 0x81FF)
	SetA16(KPrSlopGain, 0x81FF);
	AudDump(aPcompmod ? "beep IIR" : "beep FIR");
	Feed(48000, EFalse);					// 1 s
	SetA16(KPlSlopGain, 0xA000);			// mute
	SetA16(KPrSlopGain, 0xA000);
	Feed(4800, ETrue);						// 0.1 s of silence to drain
	}

static void AudioTestDfcFn(TAny*)
	{
	Kern::Printf("totoro audio: test start (two 1 kHz beeps: FIR, then IIR)");
	VarCrumb(KCrumbAudio, 0xA0000001);
	if (!MapPages())
		return;
	// ARM access to the DSP-side peripherals (Linux chal_audiospeaker.c)
	*(volatile TUint32*)(Tl3r + 0x2C) = 0xACCE5504;
	AudDump("as left");
	AmpDump("as left");
	MakeSine();

	// digital path: PLRCH L=L R=R, no SDM dither, mixer DAC1 <- PL|PR, MPM DGA gains 0
	SetA16(KSdmDther, A16(KSdmDther) & ~0x5);
	SetA16(KPlrCh, 0x000A);
	SetA16(KMixerInputSel, 0x000C);			// DAC1 <- PL|PR (Android: 0x000C)
	for (TInt i = 0; i < 4; i++)
		{
		SetA16(KMpmAddr, (TUint16)i);
		SetA16(KMpmDataH, 0);
		SetA16(KMpmDataL, 0);
		}
	SetA16(KPlSlopGain, 0xA000);
	SetA16(KPrSlopGain, 0xA000);

	// Android's playback state (captured over adb, docs/boot/logs/audio-capture-*): identity poly
	// compensation IIR and poly EQ, mixer biquads OFF here (their coefficients are write-only and come
	// from the modem's sysparms; CWM left mixer 0 at 12 biquads), mixer gains 0x1FC6, F74/F76 0x0400
	TableDump("PR IIR as left", KPCompIirCofAdd, KPCompIirCofData);
	TableDump("PR EQ as left", KPeqCofAdd, KPeqCofData);
	TableLoadIdentity(KPCompIirCofAdd, KPCompIirCofData, 0x2000);
	TableLoadIdentity(KPeqCofAdd, KPeqCofData, 0x1000);
	TableDump("PR IIR loaded", KPCompIirCofAdd, KPCompIirCofData);
	for (TInt n = 0; n < 4; n++)
		{
		SetA16(KBiquadCfg, (TUint16)(n << 14));			// mixer n: 0 biquads
		SetA16(KMixerGainChSel, (TUint16)n);
		SetA16(KMixerGainAdjust, 0x1FC6);
		}
	SetA16(0xF74, 0x0400);
	SetA16(0xF76, 0x0400);

	// loudspeaker DAC: clock on, ANACR0 driver mode (BGTCSP 3, MODE_SELL 0, DRVR_SELL 1), mid PGA, power up
	// DAC and ADC clocks on (bits 0 and 5, as Android), ANACR0 as Android while playing: 0x240020D4
	SetReg32(KHwBaseClkPwr + KHoClkAnalogPhases, Reg32(KHwBaseClkPwr + KHoClkAnalogPhases) & ~0x21u);
	// ANACR1 (IHF/EP DAC offset generators) and ANACR3 (DAC reference, PGA gain) as Android sets
	// them at boot; CWM leaves them at reset (0x180, 0x10000)
	Kern::Printf("totoro audio: ANACR1 %08x ANACR3 %08x as left", Reg32(KHwBaseSysCfg + 0x84), Reg32(KHwBaseSysCfg + 0x8C));
	SetReg32(KHwBaseSysCfg + 0x84, 0xC0000180);
	SetReg32(KHwBaseSysCfg + 0x8C, 0x00012400);
	SetReg32(KHwBaseSysCfg + KHoAnacr0, 0x240020FF);
	SetReg32(KHwBaseSysCfg + KHoAnacr0, 0x240020FF & ~(KAnacr0PwrdnD2c | KAnacr0PwrdnRef | KAnacr0PwrdnDacl | KAnacr0PwrdnDrvl));
	SetA16(KAprr, 0x0080);					// ramp up
	NKern::Sleep(NKern::TimerTicks(150));

	// MAX8986 audio amplifier: as Linux's probe + loudspeaker on (totoro pdata)
	TInt r3 = AmpRead(0x03), r8 = AmpRead(0x08);
	TBool ok = r3 >= 0 && r8 >= 0 &&
		AmpWrite(0x03, (TUint8)(r3 | 0xC0)) &&		// no slew / zero-cross
		AmpWrite(0x09, 0x01) &&						// charge pump
		AmpWrite(0x01, 0x48) &&						// HP mixers INB
		AmpWrite(0x02, 0x02) &&						// speaker mixer INA2 (Android)
		AmpWrite(0x00, 0x80 | (2 << 3)) &&			// INA differential, INA preamp 0 dB
		AmpWrite(0x05, 0x21) &&						// speaker, unmuted (Android: 0x21)
		AmpWrite(0x08, 0x90);						// enabled + SPKEN, no bypass (Android: 0x90)
	AmpDump(ok ? "on" : "on (I2C ERROR)");
	VarCrumb(KCrumbAudio, 0xA0000002 | (ok ? 0x100 : 0));

	Beep(0);
	NKern::Sleep(NKern::TimerTicks(700));
	Beep(1);

	// off: amplifier speaker off, PR path off, DAC powered down again
	TInt r8b = AmpRead(0x08);
	if (r8b >= 0)
		AmpWrite(0x08, (TUint8)(r8b & ~0x10 & ~0x80));
	SetA16(KPolyAudMod, 0);
	SetA16(KAprr, 0x0000);
	SetReg32(KHwBaseSysCfg + KHoAnacr0, Reg32(KHwBaseSysCfg + KHoAnacr0) |
			 KAnacr0PwrdnD2c | KAnacr0PwrdnRef | KAnacr0PwrdnDacl | KAnacr0PwrdnDrvl);
	AudDump("after");
	AmpDump("after");
	Kern::Printf("totoro audio: test done");
	VarCrumb(KCrumbAudio, (Reg32(KHwBaseScratch + KHoCrumb + 4 * KCrumbAudio) & ~0xFFu) | 0x03);
	}

static TDfc* AudioTestDfc;
static NTimer* AudioTestTimer;
static void AudioTestTimerFn(TAny*)
	{
	AudioTestDfc->SetDfcQ(Kern::DfcQue0());		// with EINPUT's polls: one user of I2C1 at a time
	AudioTestDfc->Add();
	}

void TotoroAudioTestInit()
	{
	if (BoardConfigIntValue("audio.test", 0) != 1)
		return;
	AudioTestDfc = new TDfc(&AudioTestDfcFn, NULL, 1);
	AudioTestTimer = new NTimer(&AudioTestTimerFn, NULL);
	if (AudioTestDfc && AudioTestTimer)
		AudioTestTimer->OneShot(NKern::TimerTicks(30000));	// after the boot trace: its lines stay in the log ring
	}
