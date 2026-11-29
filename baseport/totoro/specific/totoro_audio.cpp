// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): native AUDVOC loudspeaker driver and syborg-snd backend.
//
// Part A (hardware output, AP only — no DSP, no modem):
//   AUDVOC poly-ringer (PR) FIFO at 0x30800604 (128 stereo frames, 48 kHz S16_LE) -> PR IIR/EQ ->
//   mixer DAC1 (with MPM biquads) -> loudspeaker DAC (CLKPWR 0x140, SYSCFG ANACR1/3/0, APRR) ->
//   MAX8986 audio amplifier (I2C1 slave 0x4D; PMU slave 0x08 is never written).
//   Critical order (Linux AUDDRV_EnableHWOutput / client_SetMusicMode): PLYEN=1 (0x1405, IIR mode)
//   MUST be set before loading BIQUAD_CFG (0xFF6), MPM biquads (0xF9A/F9C/F9E), mixer gains, and
//   MPM DGAs; pure identity biquads ({0,0,0,0,0x100000} x 48) work with zero sysparm blobs.
//
// Part B (Symbian audio stack integration):
//   Implements the syborg-snd register interface (TotoroSndRead/Write via sybsnd.h) for
//   aamdaifdriver.ldd and the fake-modem pacing/keytone hooks (TotoroSndRingWritten/Pending/
//   RingSize/Beep via totoro_modem.cpp). A lightweight 1 ms GPT1 ISR hook (TotoroAudioTick)
//   mixes active PCM rings + key tones and feeds ~47 stereo frames/ms into the 128-frame FIFO.
//   Hardware power-up and idle auto-shutdown (~2 s) run on Kern::DfcQue0() (serialized with EINPUT
//   on I2C1). Board config audio.test=1 still triggers two 1 kHz test beeps 10 s after boot.

#include <syborg_priv.h>

// ---- hardware addresses and register maps
const TPhysAddr KAudvocPhys = 0x30800000;		// AHB_AUDIO_BASE_ADDR
const TPhysAddr KTl3rPhys = 0x30400000;			// AHB_TL3R
static DPlatChunkHw* AudChunk;
static DPlatChunkHw* Tl3rChunk;
static TLinAddr Aud, Tl3r;

enum
	{
	KPiFifoData1 = 0x604,		// 32-bit: [15:0] L, [31:16] R
	KAir = 0xF5C,				// AIR_R: bit 2 CCR_TONE (Fs/2 suppression + shuffler)
	KAprr = 0xF5E,				// analog power ramp
	KPolyAudMod = 0xF60,		// b14 DMA_EN, b13:10 rate, b2 PCOMPMOD (1 IIR), b0 PLYEN
	KPFifoCtrl = 0xF62,			// b15 clear out FIFO, b14:8 out thres, b7 clear in FIFO, b6:0 in thres
	KPiFifoSt = 0xF64,			// b10 OVF, b9 UDF, b8 THMET, b7:0 empty entries
	KPlrCh = 0xF66,
	KPlSlopGain = 0xF70,
	KPrSlopGain = 0xF72,
	KPeqCofAdd = 0xF88, KPeqCofData = 0xF8A,
	KPCompIirCofAdd = 0xF90, KPCompIirCofData = 0xF92,
	KMpmBiquadAddr = 0xF9A, KMpmBiquadDataH = 0xF9C, KMpmBiquadDataL = 0xF9E,
	KSdmDther = 0xFDE,
	KMixerInputSel = 0xFF0,
	KMixerGainChSel = 0xFF2,
	KMixerGainAdjust = 0xFF4,
	KBiquadCfg = 0xFF6,
	KMpmAddr = 0xFFA, KMpmDataH = 0xFFC, KMpmDataL = 0xFFE
	};
const TInt KRate48k = 5;
const TInt KOutRate = 48000;
const TInt KFifoFrames = 128;
const TUint32 KIdleOffTicks = 2048;				// ~2 s of silence before powering down amp + DAC

static inline TUint16 A16(TUint aOff) { return *(volatile TUint16*)(Aud + aOff); }
static inline void SetA16(TUint aOff, TUint16 aV) { *(volatile TUint16*)(Aud + aOff) = aV; }

// SYSCFG / CLKPWR
const TUint KHoAnacr0 = 0x80;
const TUint KHoAnacr10 = 0xA8;					// SPKRB / headset stereo DACs (DAC3=L, DAC4=R)
const TUint KHoClkAnalogPhases = 0x140;			// invert-enable: bits 0, 5 clear = DAC/ADC clocks on
const TUint32 KAnacr0PwrdnD2c = 1 << 0, KAnacr0PwrdnDacl = 1 << 1, KAnacr0PwrdnDacr = 1 << 2,
	KAnacr0PwrdnDrvl = 1 << 3, KAnacr0PwrdnDrvr = 1 << 4, KAnacr0PwrdnRef = 1 << 5;
const TUint32 KAnacr0SpkOn = 0x240020FFu & ~(KAnacr0PwrdnD2c | KAnacr0PwrdnRef | KAnacr0PwrdnDacl | KAnacr0PwrdnDrvl);
// csl_aud_drv_hw.c auddrv_pwrdn_d2c(FALSE): ANACR0.PWRDND2C (bit 0) must stay 0 even in headset mode!
const TUint32 KAnacr0HsOn = 0x240020FFu & ~KAnacr0PwrdnD2c;
const TUint32 KAnacr0AllOff = KAnacr0PwrdnD2c | KAnacr0PwrdnRef | KAnacr0PwrdnDacl | KAnacr0PwrdnDacr | KAnacr0PwrdnDrvl | KAnacr0PwrdnDrvr;
// ANACR10 bits 5:0 = PWRDNREF, PWRDNDRVR, PWRDNDRVL, PWRDNDACR, PWRDNDACL, PWRDND2C (reset = 0x3F)
const TUint32 KAnacr10HsOn = 0x00000000u;
const TUint32 KAnacr10AllOff = 0x0000003Fu;

// Headset detect: board-totoro.c HEADSET_DET_GPIO = 33 (active low in GPIPS1 bit 1, GPIO + 0x1C)
const TUint KHoGpioGpips1 = 0x1C;
const TUint32 KHeadsetDetBit = 1u << (33 - 32);

// ---- MAX8986 audio amplifier (I2C1 slave 0x4D, via shared atomic TotoroI2c1Read/Write)
const TUint8 KAmpAddr = 0x4D;
const TUint8 KHpVol = 0x16;						// HP_VOLUME_NEG_2DB (comfortable stereo level)

static TInt AmpRead(TUint8 aReg)
	{
	return TotoroI2c1Read(KAmpAddr, aReg);
	}

static TBool AmpWrite(TUint8 aReg, TUint8 aValue)
	{
	return TotoroI2c1Write(KAmpAddr, aReg, aValue);
	}

static inline TBool ReadHeadsetPin()
	{
	return (Reg32(KHwBaseGpio + KHoGpioGpips1) & KHeadsetDetBit) == 0;
	}

// ---- AUDVOC hardware bring-up / shutdown (runs only on Kern::DfcQue0())

static void TableLoadIdentity(TUint aAddrReg, TUint aDataReg, TUint16 aUnity)
	{
	SetA16(aAddrReg, 0);
	for (TInt i = 0; i < 25; i++)
		SetA16(aDataReg, (TUint16)((i % 5) == 4 ? aUnity : 0));
	}

static void LoadMixerBiquadsIdentity()
	{
	const TUint16 cfg = 0x0881;				// 8 biquads, output from stage 8, clip 1
	for (TInt m = 0; m < 4; m++)
		SetA16(KBiquadCfg, (TUint16)(cfg | (m << 14)));
	for (TInt i = 0; i < 240; i++)
		{
		if ((i % 60) == 0)
			SetA16(KMpmBiquadAddr, (TUint16)i);
		TUint32 w = (i % 5) == 4 ? 0x00100000u : 0u;
		SetA16(KMpmBiquadDataH, (TUint16)(w >> 6));
		SetA16(KMpmBiquadDataL, (TUint16)(w & 0x3F));
		}
	}

static TBool EnsureHwMapped()
	{
	if (Aud && Tl3r)
		return ETrue;
	NKern::ThreadEnterCS();
	TInt r = KErrNone;
	if (!AudChunk)
		r = DPlatChunkHw::New(AudChunk, KAudvocPhys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
	if (r == KErrNone && !Tl3rChunk)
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

// ---- syborg-snd slot & tone state (exact register map of qembian sybsnd.h / syborg_audio.c)

const TUint32 KSndId = 0xC51D0012u;
const TInt KSndSlots = 16;
enum { StRun = 1, StEos = 2, StUnder = 4, StDecErr = 8, StWm = 16, StPause = 32 };
enum { FS16 = 0, FS8 = 1, FALaw = 2, FMp3 = 3, FAac = 4, FS24in32 = 5, FS32 = 6 };

struct SSlot
	{
	TUint32 iFormat, iSwap16, iRate, iChannels, iRingAddr, iRingSize, iWatermark, iGain, iClass, iStatus, iPlanar;
	TUint64 iWpos, iRpos, iFrames;
	TBool iEosSet, iWmArmed, iPrimed;
	TInt32 iPrev[2], iCur[2];
	TUint32 iPhase;
	DPlatChunkHw* iChunk;
	const TUint8* iRingLin;
	TPhysAddr iMappedPhys;
	TUint32 iMappedSize;
	};

static SSlot Slots[KSndSlots];
static TUint32 SndMaster = 256, SndRoute, SndIntStatus, SndIntEnable;

// Stream history for the reboot chord ("AU R" lines, TotoroAudioReport): the log ring loses the start lines
// within seconds while apps run. One record per stream start; the slot's record is updated while it plays.
struct SAuRec
	{
	TUint32 iMs, iStopMs, iRate, iWritten;
	TUint64 iFrames;
	TInt32 iPeak;
	TUint32 iGain;
	TUint8 iSlot, iCh, iFmt, iOk, iClass;
	};
const TInt KAuHist = 12;
static SAuRec AuHist[KAuHist];
static TUint32 AuCount;
static TInt8 AuSlotRec[KSndSlots];				// slot -> AuHist index of its current stream, -1 none
static TInt AuMaxSlot = -1;						// highest slot ever started

static TUint32 AuMs()
	{
	return (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	}

static inline SAuRec* AuRec(TInt aSlot)		// interrupts off
	{
	const TInt i = AuSlotRec[aSlot];
	return i >= 0 ? &AuHist[i] : NULL;
	}

// Loudness timeline for AU R: per second since boot, the loudest mixed app PCM sample (before key tones and
// gain) while the output ran. Shown as one character per second: '.' output off, '0' silence (peak <= 1),
// '1'..'f' = bit length of the peak (8 = ~128, f = 16384+).
const TInt KAuSecs = 128;
static TUint8 AuSecLevel[KAuSecs];
static TUint32 AuSecStamp[KAuSecs];		// second + 1 the slot was last written (0 = never)

static void AuSecNote(TInt32 aPeak)		// tick ISR, while the output runs
	{
	const TUint32 sec = SyborgInterrupt::TickCount >> 10;
	const TInt i = (TInt)(sec % KAuSecs);
	if (AuSecStamp[i] != sec + 1)
		{
		AuSecStamp[i] = sec + 1;
		AuSecLevel[i] = 0;
		}
	TUint8 lv = 0;
	if (aPeak > 1)
		{
		lv = (TUint8)(32 - __builtin_clz((TUint32)aPeak));
		if (lv > 15)
			lv = 15;
		}
	if (lv > AuSecLevel[i])
		AuSecLevel[i] = lv;
	}

static inline void AuPeak(TInt aSlot, const TInt32* aF)	// tick ISR: loudest sample of the slot's stream
	{
	SAuRec* r = AuRec(aSlot);
	if (!r)
		return;
	const TInt32 a = aF[0] < 0 ? -aF[0] : aF[0], b = aF[1] < 0 ? -aF[1] : aF[1];
	const TInt32 m = a > b ? a : b;
	if (m > r->iPeak)
		r->iPeak = m;
	}

static void AuFinish(TInt aSlot)				// interrupts off: the stream stopped or restarts
	{
	SAuRec* r = AuRec(aSlot);
	if (r)
		{
		r->iFrames = Slots[aSlot].iFrames;
		r->iGain = Slots[aSlot].iGain;
		if (!r->iStopMs)
			r->iStopMs = AuMs();
		}
	AuSlotRec[aSlot] = -1;
	}

// side-key volume (TotoroSndVolumeStep): 11 levels, about 3 dB apart; the top one is -6 dB (owner 2026-11-19:
// unity was loud and distorted through the MAX8986 at speaker volume 0x21) and the lowest -33 dB (the step
// from silence to the old lowest, -27 dB, was too big)
static const TUint16 KVolGain[11] = { 0, 6, 8, 11, 16, 23, 32, 45, 64, 91, 128 };
static volatile TInt VolLevel = 10;
// How the side keys move the gain (board config audio.volkeys):
//  0 = never; 1 = one step per key press (until 2026-11-21: drifted from the app's own volume bar);
//  2 = follow the app (default): a key press only arms a step, which the audio server confirms. The 5800 keeps
//      its volume to itself (no DSP or audio-manager message carries it on this port), but after every step the
//      app accepts, the audio server asks the DSP for its play position (AAMdaifApi ord 5, id 2 -> MdaifDriver
//      ctl 10; aamdaifdriver calls TotoroSndVolumeConfirm there). Presses the app ignores (home screen, bar at an
//      end) produce no confirmation and no step; while a key is held, every confirmation steps (auto-repeat).
static TInt VolKeys = 2;
static TInt VolDir;									// armed direction (+1 / -1), 0 = none
static TInt VolArmed;								// presses waiting for a confirmation
static TBool VolHeld;								// the key is down: every confirmation steps
static TInt VolHeldSteps;							// confirmations while held
static TUint32 VolDeadline;						// tick count after which armed presses expire
const TInt KVolConfirmMs = 1500;					// a confirmation came 0.1-0.5 s after the release (handset logs)

// peak meter (board config audio.peak=1): the loudest mixed PCM sample before the gain, printed every ~2 s
// while a stream plays (the tick ISR records it, a DFC prints it)
static TBool PeakLog;
static volatile TInt32 PeakAcc, PeakLast;
static TUint64 PeakNext;
static TDfc* PeakDfc;
static void PeakDfcFn(TAny*)
	{
	Kern::Printf("totoro audio: peak %d (gain level %d/10)", PeakLast, VolLevel);
	}
static TUint64 SndClock;

// Tone generator (key tones from ISI 0x0B 0x14 / audio.test=1)
static volatile TUint32 TonePhase, ToneInc, ToneLen, ToneLeft, ToneGain;
static volatile TUint32 TonePhase2, ToneInc2;	// DTMF: the second tone (0 = none)

// Hardware power state
static volatile TBool HwActive;				// true when AUDVOC + DAC + amp are on and ISR may feed FIFO
static volatile TBool WantHw;				// true when slots or tone want hardware powered on
static volatile TBool HeadsetIn;			// debounced GPIO 33 state (true = 3.5 mm headphones plugged in)
static TBool HwHeadset;						// route currently applied to AUDVOC/ANACR0/MAX8986
static TBool HeadsetEnabled = ETrue;		// board config audio.headset (default 1)
static TUint32 HeadsetPollDiv;
static TBool HeadsetLastRaw;
static volatile TUint32 IdleTicks;
static volatile TUint32 UnderflowPolls;
static TDfc* HwDfc;

// One-shot diagnostic dump on first F3 0x34 ring write (to verify 5800's exact PCM layout)
static volatile TBool RingDumpDone;
static volatile TBool RingDumpPending;
static TInt RingDumpSlot;
static TUint32 RingDumpPos, RingDumpAdv, RingDumpRate, RingDumpCh, RingDumpFmt, RingDumpPlanar;
static TUint32 RingDumpHead[8];
static TUint32 RingDumpMid[4];

// Quarter-wave sine LUT: 65 entries for [0, pi/2], amplitude 32767
static const TInt16 KSinQ[65] = {
	    0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
	 6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
	12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
	18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
	23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
	27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
	30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
	32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
	32767
	};

static inline TInt32 SinFromPhase(TUint32 aPhase)
	{
	TUint idx = aPhase >> 24;				// 0..255
	if (idx < 64)
		return KSinQ[idx];
	if (idx < 128)
		return KSinQ[128 - idx];
	if (idx < 192)
		return -KSinQ[idx - 128];
	return -KSinQ[256 - idx];
	}

static inline TUint32 SampleBytes(TUint32 aFmt)
	{
	return aFmt == FS16 ? 2u : aFmt >= FS24in32 ? 4u : 1u;
	}

static inline TUint32 FrameBytes(const SSlot& s)
	{
	return SampleBytes(s.iFormat) * (s.iChannels == 2 ? 2u : 1u);
	}

static inline TUint32 SlotUnit(const SSlot& s)
	{
	if (s.iFormat == FMp3 || s.iFormat == FAac)
		return 1u;
	return (s.iPlanar && s.iChannels == 2) ? (s.iPlanar * FrameBytes(s)) : FrameBytes(s);
	}

static inline TUint32 SlotQueued(const SSlot& s)
	{
	TUint64 q = s.iWpos > s.iRpos ? s.iWpos - s.iRpos : 0;
	return q > s.iRingSize ? s.iRingSize : (TUint32)q;
	}

static inline TUint32 RingReadU32(const SSlot& s, TUint32 aOff)
	{
	const TUint8* p = s.iRingLin;
	TUint32 sz = s.iRingSize;
	aOff %= sz;
	if (aOff + 4 <= sz)
		return (TUint32)p[aOff] | ((TUint32)p[aOff + 1] << 8) | ((TUint32)p[aOff + 2] << 16) | ((TUint32)p[aOff + 3] << 24);
	return (TUint32)p[aOff] | ((TUint32)p[(aOff + 1) % sz] << 8) |
		   ((TUint32)p[(aOff + 2) % sz] << 16) | ((TUint32)p[(aOff + 3) % sz] << 24);
	}

static inline TInt32 RingReadSample(const SSlot& s, TUint32 aOff)
	{
	const TUint8* p = s.iRingLin;
	TUint32 sz = s.iRingSize;
	aOff %= sz;
	switch (s.iFormat)
		{
	case FS16:
		{
		TUint16 u = (TUint16)p[aOff] | ((TUint16)p[(aOff + 1) % sz] << 8);
		return (TInt16)u;
		}
	case FS8:
		return (TInt32)(TInt8)p[aOff] << 8;
	case FS24in32:
		{
		TInt32 w = (TInt32)RingReadU32(s, aOff) >> 8;
		return w > 32767 ? 32767 : w < -32768 ? -32768 : w;
		}
	case FS32:
		return (TInt32)RingReadU32(s, aOff) >> 16;
	default:
		return 0;
		}
	}

static TBool SlotNextFrame(SSlot& s, TInt32 aOut[2])
	{
	if (!s.iRingLin || !s.iRingSize)
		return EFalse;
	TUint32 fb = FrameBytes(s);
	TUint32 unit = SlotUnit(s);
	if (s.iPlanar && s.iChannels == 2)
		{
		TUint32 ss = SampleBytes(s.iFormat);
		TUint32 at = (TUint32)(s.iRpos % unit);
		if (SlotQueued(s) + at < unit)
			return EFalse;
		TUint32 base = (TUint32)((s.iRpos - at) % s.iRingSize);
		aOut[0] = RingReadSample(s, base + at);
		aOut[1] = RingReadSample(s, base + s.iPlanar * ss + at);
		s.iRpos += ss;
		if (at + ss >= s.iPlanar * ss)
			s.iRpos += s.iPlanar * ss;
		return ETrue;
		}
	if (SlotQueued(s) < fb)
		return EFalse;
	TUint32 off = (TUint32)(s.iRpos % s.iRingSize);
	aOut[0] = RingReadSample(s, off);
	aOut[1] = s.iChannels == 2 ? RingReadSample(s, off + SampleBytes(s.iFormat)) : aOut[0];
	s.iRpos += fb;
	return ETrue;
	}

// Callers run in every context (the modem core on its private stack with interrupts off, aamdaifdriver's
// thread, timer callbacks): they only raise this flag. The 1 ms tick ISR queues the DFC (TDfc::Add is an
// ISR call), so no scheduler call ever runs on the modem stack (2026-11-19: a dialler key tone was followed
// by a kernel fault with the IRQ stack pointer off its stack).
static volatile TBool HwDfcWanted;
static void ScheduleHwDfc()
	{
	HwDfcWanted = ETrue;
	}

static inline void SetMixerInput(TUint aMixer, TUint16 aInputs)
	{
	// Match chal_audiomixer_AddInput: write PATHSEL (bits 15:14) first, then INPUT_TO_MIX (bits 4:0)
	TUint16 sel = (TUint16)(aMixer << 14);
	SetA16(KMixerInputSel, sel);
	SetA16(KMixerInputSel, (TUint16)(sel | aInputs));
	}

static TBool ApplyOutputRoute(TBool aHeadset)
	{
	// Configure AUDVOC mixer routing (DAC1 for loudspeaker, DAC3/DAC4 for stereo headphones),
	// SYSCFG ANACR0 (SPKRA + shared D2C) vs ANACR10 (SPKRB), and MAX8986 audio amp.
	if (aHeadset)
		{
		SetMixerInput(0, 0x00);						// DAC1 <- none
		SetMixerInput(1, 0x00);						// DAC2 <- none
		SetMixerInput(2, 0x04);						// DAC3 (HS L) <- PL
		SetMixerInput(3, 0x08);						// DAC4 (HS R) <- PR
		SetReg32(KHwBaseSysCfg + KHoAnacr0, KAnacr0HsOn);
		SetReg32(KHwBaseSysCfg + KHoAnacr10, KAnacr10HsOn);
		SetA16(KAprr, 0x0080);
		return AmpWrite(0x09, 0x01) &&				// charge pump on
			AmpWrite(0x01, 0x48) &&					// HP_MIXER: HPL <- INB1, HPR <- INB2
			AmpWrite(0x02, 0x02) &&					// SP_MIXER: SPK <- INA2
			AmpWrite(0x00, 0x92) &&					// INPUT_GAIN: INA diff 0dB, INB SE 0dB
			AmpWrite(0x03, (TUint8)(0xC0 | KHpVol)) &&	// HP_LEFT unmuted
			AmpWrite(0x04, KHpVol) &&				// HP_RIGHT unmuted
			AmpWrite(0x08, 0x86);					// PM: SHDN | HPLEN | HPREN (SPKEN off)
		}
	else
		{
		SetMixerInput(0, 0x0C);						// DAC1 (IHF) <- PL|PR (mono speaker)
		SetMixerInput(1, 0x00);						// DAC2 <- none
		SetMixerInput(2, 0x00);						// DAC3 <- none
		SetMixerInput(3, 0x00);						// DAC4 <- none
		SetReg32(KHwBaseSysCfg + KHoAnacr10, KAnacr10AllOff);
		SetReg32(KHwBaseSysCfg + KHoAnacr0, KAnacr0SpkOn);
		SetA16(KAprr, 0x0080);
		return AmpWrite(0x09, 0x01) &&
			AmpWrite(0x01, 0x48) &&
			AmpWrite(0x02, 0x02) &&
			AmpWrite(0x00, 0x90) &&
			AmpWrite(0x03, 0xE0) &&					// HP_LEFT muted (slew/zcd off)
			AmpWrite(0x04, 0x20) &&					// HP_RIGHT muted
			AmpWrite(0x05, 0x21) &&					// SPEAKER vol
			AmpWrite(0x08, 0x90);					// PM: SHDN | SPKEN (HP off)
		}
	}

static void HwPowerOn()
	{
	if (HwActive || !EnsureHwMapped())
		return;
	const TBool hs = HeadsetEnabled && ReadHeadsetPin();
	HeadsetIn = hs;
	// ARM access to DSP-side peripherals (Linux chal_audiospeaker.c)
	*(volatile TUint32*)(Tl3r + 0x2C) = 0xACCE5504;

	// 1. Digital path setup & PLYEN=1 FIRST (Linux AUDDRV_EnableHWOutput(AUDDRV_RINGTONE_OUTPUT))
	SetA16(KSdmDther, A16(KSdmDther) & ~0x5);
	SetA16(KAir, A16(KAir) | 0x0004);		// CCR_TONE=1 (Fs/2 suppression + shuffler)
	SetA16(KPlrCh, 0x000A);					// L=L, R=R
	SetMixerInput(0, hs ? 0x00 : 0x0C);
	SetMixerInput(1, 0x00);
	SetMixerInput(2, hs ? 0x04 : 0x00);
	SetMixerInput(3, hs ? 0x08 : 0x00);
	SetA16(KPlSlopGain, 0xA000);			// muted while configuring
	SetA16(KPrSlopGain, 0xA000);
	SetA16(0xF74, 0x0400);
	SetA16(0xF76, 0x0400);

	SetA16(KPolyAudMod, 0x0004);			// PCOMPMOD=1 (IIR), PLYEN=0
	SetA16(KPFifoCtrl, 0x8000);
	SetA16(KPFifoCtrl, 0x0000);
	SetA16(KPFifoCtrl, 0x0080);
	SetA16(KPFifoCtrl, 0x0000);
	SetA16(KPFifoCtrl, 0x4041);
	for (TInt i = 0; i < KFifoFrames - 1; i++)
		*(volatile TUint32*)(Aud + KPiFifoData1) = 0;
	SetA16(KPolyAudMod, (TUint16)((KRate48k << 10) | 0x0004));
	SetA16(KPolyAudMod, (TUint16)((KRate48k << 10) | 0x0004 | 1));	// 0x1405: 48 kHz, IIR, PLYEN=1

	// 2. After PLYEN=1 (Linux client_SetMusicMode): PR IIR, PR EQ, mixer biquads, mixer gains, MPM DGAs
	TableLoadIdentity(KPCompIirCofAdd, KPCompIirCofData, 0x2000);
	TableLoadIdentity(KPeqCofAdd, KPeqCofData, 0x1000);
	LoadMixerBiquadsIdentity();
	for (TInt n = 0; n < 4; n++)
		{
		SetA16(KMixerGainChSel, (TUint16)n);
		SetA16(KMixerGainAdjust, 0x1FC6);
		}
	for (TInt i = 0; i < 4; i++)
		{
		SetA16(KMpmAddr, (TUint16)i);
		SetA16(KMpmDataH, 0);
		SetA16(KMpmDataL, 0);
		}

	// 3. Analog DACs + MAX8986 amplifier (loudspeaker ANACR0 or stereo headphones ANACR10)
	SetReg32(KHwBaseClkPwr + KHoClkAnalogPhases, Reg32(KHwBaseClkPwr + KHoClkAnalogPhases) & ~0x21u);
	SetReg32(KHwBaseSysCfg + 0x84, 0xC0000180);
	SetReg32(KHwBaseSysCfg + 0x8C, 0x00012400);
	SetReg32(KHwBaseSysCfg + KHoAnacr0, 0x240020FF);
	SetReg32(KHwBaseSysCfg + KHoAnacr10, KAnacr10AllOff);
	if (hs)
		{
		SetReg32(KHwBaseSysCfg + KHoAnacr0, KAnacr0HsOn);
		SetReg32(KHwBaseSysCfg + KHoAnacr10, KAnacr10HsOn);
		}
	else
		SetReg32(KHwBaseSysCfg + KHoAnacr0, KAnacr0SpkOn);
	SetA16(KAprr, 0x0080);					// ramp up
	NKern::Sleep(NKern::TimerTicks(50));

	TBool ok = ApplyOutputRoute(hs);
	HwHeadset = hs;

	// 5. Prime FIFO with silence, unmute slope gains, and hand FIFO feeding to the 1 ms GPT1 ISR
	for (TInt i = 0; i < 64; i++)
		*(volatile TUint32*)(Aud + KPiFifoData1) = 0;
	SetA16(KPlSlopGain, 0x81FF);
	SetA16(KPrSlopGain, 0x81FF);
	TInt irq = NKern::DisableAllInterrupts();
	IdleTicks = 0;
	UnderflowPolls = 0;
	HwActive = ETrue;
	NKern::RestoreInterrupts(irq);
	Kern::Printf("totoro audio: hw on (%s, amp %s, BQADDR %04x BQCFG %04x)",
				 hs ? "headset" : "speaker", ok ? "ok" : "I2C ERR", A16(KMpmBiquadAddr), A16(KBiquadCfg));
	}

static void HwPowerOff()
	{
	TInt irq = NKern::DisableAllInterrupts();
	if (WantHw || !HwActive)
		{
		NKern::RestoreInterrupts(irq);
		return;
		}
	HwActive = EFalse;
	TUint32 udf = UnderflowPolls;
	NKern::RestoreInterrupts(irq);

	SetA16(KPlSlopGain, 0xA000);
	SetA16(KPrSlopGain, 0xA000);
	TInt r8 = AmpRead(0x08);
	if (r8 >= 0)
		AmpWrite(0x08, (TUint8)(r8 & ~0x96));
	SetA16(KPolyAudMod, 0);
	SetA16(KAprr, 0x0000);
	SetReg32(KHwBaseSysCfg + KHoAnacr0, Reg32(KHwBaseSysCfg + KHoAnacr0) | KAnacr0AllOff);
	SetReg32(KHwBaseSysCfg + KHoAnacr10, Reg32(KHwBaseSysCfg + KHoAnacr10) | KAnacr10AllOff);
	SetReg32(KHwBaseClkPwr + KHoClkAnalogPhases, Reg32(KHwBaseClkPwr + KHoClkAnalogPhases) | 0x21u);
	Kern::Printf("totoro audio: hw off (underflows %d)", udf);
	}

static void HwDfcFn(TAny*)
	{
	if (RingDumpPending)
		{
		RingDumpPending = EFalse;
		Kern::Printf("totoro audio: first ring write slot %d pos %x adv %x fmt %d %dHz %dch planar %d",
					 RingDumpSlot, RingDumpPos, RingDumpAdv, RingDumpFmt, RingDumpRate, RingDumpCh, RingDumpPlanar);
		Kern::Printf("totoro audio: head %08x %08x %08x %08x %08x %08x %08x %08x",
					 RingDumpHead[0], RingDumpHead[1], RingDumpHead[2], RingDumpHead[3],
					 RingDumpHead[4], RingDumpHead[5], RingDumpHead[6], RingDumpHead[7]);
		Kern::Printf("totoro audio: +960 %08x %08x %08x %08x",
					 RingDumpMid[0], RingDumpMid[1], RingDumpMid[2], RingDumpMid[3]);
		}
	if (WantHw && !HwActive)
		HwPowerOn();
	else if (!WantHw && HwActive)
		HwPowerOff();
	else if (HwActive && HeadsetIn != HwHeadset)
		{
		const TBool hs = HeadsetIn;
		TBool ok = ApplyOutputRoute(hs);
		HwHeadset = hs;
		Kern::Printf("totoro audio: switched to %s (amp %s)", hs ? "headset" : "speaker", ok ? "ok" : "I2C ERR");
		}
	TotoroModemSetHeadset(HeadsetIn);	// no-op when unchanged
	}

// ---- 1 ms GPT1 ISR feeder (called from SyborgInterrupt::MsTimerTick)

void TotoroAudioTick()
	{
	if (HeadsetEnabled && (++HeadsetPollDiv & 255) == 0)
		{
		TBool raw = ReadHeadsetPin();
		if (raw == HeadsetLastRaw && raw != HeadsetIn)
			{
			HeadsetIn = raw;
			HwDfcWanted = ETrue;		// route switch (when active) and S60's accessory state (always)
			}
		HeadsetLastRaw = raw;
		}
	if (HwDfcWanted && HwDfc)
		{
		HwDfcWanted = EFalse;
		HwDfc->Add();
		}
	if (!HwActive || !Aud)
		return;
	TUint16 st = A16(KPiFifoSt);
	if (st & 0x200)
		++UnderflowPolls;
	TInt n = st & 0xFF;
	if (n == 0)
		return;
	if (n > KFifoFrames)
		n = KFifoFrames;

	volatile TUint32* fifo = (volatile TUint32*)(Aud + KPiFifoData1);
	TBool anyAudio = EFalse;
	TInt32 tickPeak = 0;		// loudest mixed app PCM sample this tick (before tones and gain), for AuSec

	// the running slots, once per tick: all KSndSlots (until 2026-11-26 only 0..3 were mixed, so a stream
	// the driver put in a higher slot was accepted and fed but never heard)
	TUint32 live = 0;
	for (TInt k = 0; k < KSndSlots; k++)
		if ((Slots[k].iStatus & (StRun | StPause)) == StRun && Slots[k].iRingLin)
			live |= 1u << k;

	for (TInt i = 0; i < n; i++)
		{
		TInt32 l = 0, r = 0;

		// Mix active PCM slots
		for (TUint32 m = live; m; )
			{
			const TInt k = 31 - __builtin_clz(m & (0u - m));
			m &= m - 1;
			SSlot& sl = Slots[k];
			TInt32 gain = (TInt32)sl.iGain;
			if (sl.iRate == (TUint32)KOutRate)
				{
				TInt32 f[2];
				if (SlotNextFrame(sl, f))
					{
					l += (f[0] * gain) >> 8;
					r += (f[1] * gain) >> 8;
					sl.iFrames++;
					anyAudio = ETrue;
					AuPeak(k, f);
					}
				}
			else if (sl.iRate > 0)
				{
				TUint32 step = (TUint32)(((TUint64)sl.iRate << 16) / (TUint32)KOutRate);
				if (!sl.iPrimed)
					{
					if (!SlotNextFrame(sl, sl.iCur))
						continue;
					sl.iPrev[0] = sl.iCur[0];
					sl.iPrev[1] = sl.iCur[1];
					sl.iPrimed = ETrue;
					sl.iPhase = 0;
					}
				TBool ok = ETrue;
				while (sl.iPhase >= 0x10000u)
					{
					TInt32 f[2];
					if (!SlotNextFrame(sl, f))
						{
						ok = EFalse;
						break;
						}
					sl.iPrev[0] = sl.iCur[0];
					sl.iPrev[1] = sl.iCur[1];
					sl.iCur[0] = f[0];
					sl.iCur[1] = f[1];
					sl.iPhase -= 0x10000u;
					sl.iFrames++;
					AuPeak(k, f);
					}
				if (ok)
					{
					TInt32 fr = (TInt32)sl.iPhase;
					TInt32 fl = sl.iPrev[0] + (((sl.iCur[0] - sl.iPrev[0]) * fr) >> 16);
					TInt32 fr2 = sl.iPrev[1] + (((sl.iCur[1] - sl.iPrev[1]) * fr) >> 16);
					l += (fl * gain) >> 8;
					r += (fr2 * gain) >> 8;
					sl.iPhase += step;
					anyAudio = ETrue;
					}
				}
			}
		{
			const TInt32 al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
			const TInt32 m = al > ar ? al : ar;
			if (m > tickPeak)
				tickPeak = m;
			if (PeakLog && m > PeakAcc)
				PeakAcc = m;
			}

		// Mix keytone / beep synthesizer (4 ms linear fade-in/out)
		if (ToneLeft > 0)
			{
			TUint32 left = ToneLeft;
			TUint32 pos = ToneLen - left;
			const TUint32 fade = 192;		// 4 ms at 48 kHz
			TUint32 env = pos < fade ? pos : (left < fade ? left : fade);
			TInt32 w = SinFromPhase(TonePhase);
			if (ToneInc2)
				{
				w = (w + SinFromPhase(TonePhase2)) >> 1;	// DTMF pair, half level each
				TonePhase2 += ToneInc2;
				}
			TInt32 v = (w * (TInt32)ToneGain) >> 8;
			if (env < fade)
				v = (v * (TInt32)env) / (TInt32)fade;
			TonePhase += ToneInc;
			ToneLeft = left - 1;
			l += v;
			r += v;
			anyAudio = ETrue;
			}

		const TInt32 g = (TInt32)((SndMaster * KVolGain[VolLevel]) >> 8);
		l = (l * g) >> 8;
		r = (r * g) >> 8;
		if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
		if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
		*fifo = ((TUint32)(TUint16)(TInt16)r << 16) | (TUint16)(TInt16)l;
		}

	AuSecNote(tickPeak);
	SndClock += (TUint64)n;
	if (PeakLog && PeakDfc && SndClock >= PeakNext)
		{
		if (PeakAcc)
			{
			PeakLast = PeakAcc;
			PeakAcc = 0;
			PeakDfc->Add();
			}
		PeakNext = SndClock + 2 * KOutRate;
		}
	if (anyAudio)
		IdleTicks = 0;
	else if (++IdleTicks >= KIdleOffTicks && WantHw)
		{
		WantHw = EFalse;
		ScheduleHwDfc();
		}
	}

// ---- syborg-snd register interface (exported to aamdaifdriver via sybsnd.h)

EXPORT_C TUint32 TotoroSndRead(TUint32 aAddr)
	{
	if (aAddr < KHwSVPAudioDevice || aAddr >= KHwSVPAudioDevice + 0x1000 || (aAddr & 3))
		return 0;
	TUint32 off = aAddr - KHwSVPAudioDevice;
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 v = 0;
	if (off >= 0x100)
		{
		TInt k = (TInt)((off - 0x100) / 0x40);
		if (k < KSndSlots)
			{
			SSlot& s = Slots[k];
			switch ((off & 0x3F) >> 2)
				{
			case 1: v = s.iFormat | (s.iSwap16 << 8); break;
			case 2: v = s.iRate; break;
			case 3: v = s.iChannels; break;
			case 4: v = s.iRingAddr; break;
			case 5: v = s.iRingSize; break;
			case 6: v = (TUint32)s.iWpos; break;
			case 7: v = (TUint32)s.iRpos; break;
			case 8: v = s.iWatermark; break;
			case 9: v = s.iGain; break;
			case 10: v = s.iClass; break;
			case 11: v = s.iStatus; s.iStatus &= ~StUnder; break;
			case 12: v = (TUint32)s.iFrames; break;
			case 13: v = (TUint32)(s.iFrames >> 32); break;
			case 14: v = s.iPlanar; break;
			default: break;
				}
			}
		}
	else
		{
		switch (off >> 2)
			{
		case 0: v = KSndId; break;
		case 1: v = (TUint32)(KSndSlots << 8); break;
		case 2: v = (TUint32)SndClock; break;
		case 3: v = (TUint32)(SndClock >> 32); break;
		case 4: v = SndMaster; break;
		case 5: v = SndRoute; break;
		case 6: v = SndIntStatus; break;
		case 7: v = SndIntEnable; break;
		case 8: v = KSndSlots - 1; break;
		default: break;
			}
		}
	NKern::RestoreInterrupts(irq);
	return v;
	}

static void SlotStartThread(TInt aSlot)
	{
	SSlot& s = Slots[aSlot];
	// Stop first under IRQ lock so ISR is not reading iRingLin while we remap
	TInt irq = NKern::DisableAllInterrupts();
	s.iStatus &= ~(StRun | StPause);
	s.iEosSet = EFalse;
	TUint32 phys = s.iRingAddr;
	TUint32 size = s.iRingSize;
	TUint32 rate = s.iRate;
	TUint32 fmt = s.iFormat;
	NKern::RestoreInterrupts(irq);

	TBool ok = size >= 16 && size <= 16u * 1024u * 1024u && fmt <= FS32 && rate > 0 && rate <= 192000;
	DPlatChunkHw* newChunk = s.iChunk;
	const TUint8* newLin = s.iRingLin;
	TPhysAddr newPhys = s.iMappedPhys;
	TUint32 newSize = s.iMappedSize;

	if (ok && (phys != s.iMappedPhys || size != s.iMappedSize || !s.iChunk))
		{
		// Map the ring page-aligned, uncached write-combining (matches aamdaifdriver's EMapAttrBufferedC)
		TPhysAddr pagePhys = phys & ~0xFFFu;
		TUint32 pageOff = phys & 0xFFFu;
		TUint32 mapSize = (size + pageOff + 0xFFFu) & ~0xFFFu;
		DPlatChunkHw* oldChunk = s.iChunk;
		newChunk = NULL;
		NKern::ThreadEnterCS();
		if (oldChunk)
			oldChunk->Close(NULL);
		TInt r = DPlatChunkHw::New(newChunk, pagePhys, mapSize, EMapAttrSupRw | EMapAttrBufferedC);
		NKern::ThreadLeaveCS();
		if (r == KErrNone && newChunk)
			{
			newLin = (const TUint8*)(newChunk->LinearAddress() + pageOff);
			newPhys = phys;
			newSize = size;
			}
		else
			{
			Kern::Printf("totoro audio: slot %d ring map phys %08x size %x failed %d", aSlot, phys, size, r);
			newChunk = NULL;
			newLin = NULL;
			newPhys = 0;
			newSize = 0;
			ok = EFalse;
			}
		}

	irq = NKern::DisableAllInterrupts();
	AuFinish(aSlot);
		{
		const TInt idx = (TInt)(AuCount++ % KAuHist);
		for (TInt k = 0; k < KSndSlots; k++)		// the oldest record is reused: no slot points at it any more
			if (AuSlotRec[k] == idx)
				AuSlotRec[k] = -1;
		SAuRec& a = AuHist[idx];
		memclr(&a, sizeof(a));
		a.iMs = AuMs();
		a.iRate = rate;
		a.iSlot = (TUint8)aSlot;
		a.iCh = (TUint8)s.iChannels;
		a.iFmt = (TUint8)fmt;
		a.iOk = (TUint8)ok;
		a.iClass = (TUint8)s.iClass;
		AuSlotRec[aSlot] = (TInt8)idx;
		if (aSlot > AuMaxSlot)
			AuMaxSlot = aSlot;
		}
	s.iChunk = newChunk;
	s.iRingLin = newLin;
	s.iMappedPhys = newPhys;
	s.iMappedSize = newSize;
	s.iWpos = s.iRpos = s.iFrames = 0;
	s.iPrimed = EFalse;
	s.iPhase = 0;
	s.iWmArmed = ETrue;
	s.iStatus = ok ? StRun : StDecErr;
	const TUint32 ch = s.iChannels, planar = s.iPlanar, cls = s.iClass;
	NKern::RestoreInterrupts(irq);
	// every stream start (thread context): which apps' sound reaches the engine, and in what format
	Kern::Printf("totoro audio: slot %d start %dHz %dch fmt %d planar %d class %d ring %x %s",
				 aSlot, rate, ch, fmt, planar, cls, size, ok ? "ok" : "REJECTED");
	}

EXPORT_C void TotoroSndWrite(TUint32 aAddr, TUint32 aValue)
	{
	if (aAddr < KHwSVPAudioDevice || aAddr >= KHwSVPAudioDevice + 0x1000 || (aAddr & 3))
		return;
	TUint32 off = aAddr - KHwSVPAudioDevice;
	if (off >= 0x100)
		{
		TInt k = (TInt)((off - 0x100) / 0x40);
		if (k >= KSndSlots)
			return;
		TInt r = (TInt)((off & 0x3F) >> 2);
		if (r == 0)
			{
			if (aValue & 2)
				{
				TInt irq = NKern::DisableAllInterrupts();
				Slots[k].iStatus &= ~(StRun | StPause);
				Slots[k].iEosSet = EFalse;
				AuFinish(k);
				NKern::RestoreInterrupts(irq);
				}
			if (aValue & 1)
				SlotStartThread(k);
			if (aValue & (4 | 8 | 16))
				{
				TInt irq = NKern::DisableAllInterrupts();
				if (aValue & 4) Slots[k].iStatus |= StPause;
				if (aValue & 8) Slots[k].iStatus &= ~StPause;
				if (aValue & 16) { Slots[k].iEosSet = ETrue; Slots[k].iStatus &= ~StEos; }
				NKern::RestoreInterrupts(irq);
				}
			return;
			}
		TInt irq = NKern::DisableAllInterrupts();
		SSlot& s = Slots[k];
		TBool running = (s.iStatus & StRun) != 0;
		if (r == 6 && running)
			{
			TUint32 d = aValue - (TUint32)s.iWpos;
			if (d <= s.iRingSize - SlotQueued(s))
				{
				if (SAuRec* a = AuRec(k))
					a->iWritten += d;
				s.iWpos += d;
				s.iWmArmed = ETrue;
				s.iStatus &= ~StWm;
				WantHw = ETrue;
				IdleTicks = 0;
				if (!HwActive)
					ScheduleHwDfc();
				}
			}
		else if (r == 8) { s.iWatermark = aValue; s.iWmArmed = ETrue; }
		else if (r == 9) s.iGain = aValue < 1024 ? aValue : 1024;
		else if (r == 10) s.iClass = aValue;
		else if (!running)
			{
			if (r == 1) { s.iFormat = aValue & 0xFF; s.iSwap16 = (aValue >> 8) & 1; }
			else if (r == 2) s.iRate = aValue;
			else if (r == 3) s.iChannels = aValue == 1 ? 1 : 2;
			else if (r == 4) s.iRingAddr = aValue;
			else if (r == 5) s.iRingSize = aValue;
			else if (r == 14) s.iPlanar = aValue;
			}
		NKern::RestoreInterrupts(irq);
		return;
		}

	TInt irq = NKern::DisableAllInterrupts();
	switch (off >> 2)
		{
	case 4: SndMaster = aValue < 1024 ? aValue : 1024; break;
	case 5: SndRoute = aValue; break;
	case 6: SndIntStatus &= ~aValue; break;
	case 7: SndIntEnable = aValue; break;
	default: break;
		}
	NKern::RestoreInterrupts(irq);
	}

// ---- fake-modem host hooks (called from totoro_modem.cpp with interrupts disabled)

TBool TotoroSndRingWritten(TInt aSlot, TUint32 aPos, TUint64* aTarget)
	{
	if (aSlot < 0 || aSlot >= KSndSlots)
		return EFalse;
	SSlot& sl = Slots[aSlot];
	if (!(sl.iStatus & StRun) || !sl.iRingSize)
		return EFalse;
	TUint32 size = sl.iRingSize;
	TUint32 d = ((aPos % size) + size - (TUint32)(sl.iWpos % size)) % size;
	TUint32 room = size - SlotQueued(sl);
	if (d > room)
		{
		TUint32 unit = SlotUnit(sl);
		TUint32 drop = d - room;
		drop = ((drop + unit - 1) / unit) * unit;
		TUint32 q = SlotQueued(sl);
		sl.iRpos += drop < q ? drop : q;
		sl.iPrimed = EFalse;
		}
	if (SAuRec* a = AuRec(aSlot))
		a->iWritten += d;
	sl.iWpos += d;
	if (sl.iWpos > sl.iRpos + size)
		sl.iRpos = sl.iWpos - size;
	sl.iWmArmed = ETrue;
	if (aTarget)
		*aTarget = sl.iWpos;

	// Capture first non-empty write for format verification in log
	if (!RingDumpDone && sl.iRingLin && d >= 64)
		{
		RingDumpDone = ETrue;
		RingDumpSlot = aSlot;
		RingDumpPos = aPos;
		RingDumpAdv = d;
		RingDumpRate = sl.iRate;
		RingDumpCh = sl.iChannels;
		RingDumpFmt = sl.iFormat;
		RingDumpPlanar = sl.iPlanar;
		for (TInt i = 0; i < 8; i++)
			RingDumpHead[i] = RingReadU32(sl, (TUint32)(i * 4));
		for (TInt i = 0; i < 4; i++)
			RingDumpMid[i] = RingReadU32(sl, (TUint32)(960 + i * 4));
		RingDumpPending = ETrue;
		ScheduleHwDfc();
		}

	WantHw = ETrue;
	IdleTicks = 0;
	if (!HwActive)
		ScheduleHwDfc();
	return ETrue;
	}

TUint32 TotoroSndPending(TInt aSlot, TUint64 aTarget)
	{
	if (aSlot < 0 || aSlot >= KSndSlots)
		return 0;
	const SSlot& sl = Slots[aSlot];
	if (!(sl.iStatus & StRun))
		return 0;
	if (aTarget <= sl.iRpos)
		return 0;
	TUint64 diff = aTarget - sl.iRpos;
	return diff > 0xFFFFFFFFu ? 0xFFFFFFFFu : (TUint32)diff;
	}

TUint32 TotoroSndRingSize(TInt aSlot)
	{
	if (aSlot < 0 || aSlot >= KSndSlots)
		return 0;
	return Slots[aSlot].iRingSize;
	}

// aHz bits 31..16: a second tone (the modem core's DTMF key tones), 0 = a single tone
void TotoroSndBeep(TUint32 aHz, TUint32 aMs, TUint32 aGain)
	{
	const TUint32 hz2 = aHz >> 16;
	aHz &= 0xFFFF;
	if (!aHz || aHz >= (TUint32)(KOutRate / 2) || hz2 >= (TUint32)(KOutRate / 2) || !aMs || aMs > 10000)
		return;
	ToneInc = (TUint32)(((TUint64)aHz << 32) / (TUint32)KOutRate);
	ToneInc2 = (TUint32)(((TUint64)hz2 << 32) / (TUint32)KOutRate);
	TonePhase2 = 0;
	ToneLen = (TUint32)(KOutRate / 1000) * aMs;
	ToneLeft = ToneLen;
	TonePhase = 0;
	ToneGain = aGain < 256 ? aGain : 256;
	WantHw = ETrue;
	IdleTicks = 0;
	if (!HwActive)
		ScheduleHwDfc();
	}

static TInt VolApply(TInt aDir)
	{
	TInt v = VolLevel + (aDir > 0 ? 1 : aDir < 0 ? -1 : 0);
	VolLevel = v < 0 ? 0 : v > 10 ? 10 : v;
	return VolLevel;
	}

// Side key (EINPUT): aDir +1 / -1 on key down, 0 on key up
EXPORT_C TInt TotoroSndVolumeStep(TInt aDir)
	{
	if (VolKeys == 1)
		{
		if (aDir)
			Kern::Printf("totoro audio: volume %d/10", VolApply(aDir));
		return VolLevel;
		}
	if (VolKeys != 2)
		return VolLevel;
	const TUint32 now = NKern::TickCount();
	TInt irq = NKern::DisableAllInterrupts();
	if (aDir)
		{
		if (aDir != VolDir || (TInt)(now - VolDeadline) > 0)
			VolArmed = 0;					// other direction, or the last presses expired
		VolDir = aDir;
		if (VolArmed < 5)
			VolArmed++;
		VolHeld = ETrue;
		VolHeldSteps = 0;
		VolDeadline = now + NKern::TimerTicks(KVolConfirmMs);
		}
	else if (VolHeld)
		{
		VolHeld = EFalse;
		if (VolHeldSteps > 1)				// auto-repeat already stepped for this press
			VolArmed = 0;
		VolDeadline = now + NKern::TimerTicks(KVolConfirmMs);
		}
	NKern::RestoreInterrupts(irq);
	return VolLevel;
	}

// aamdaifdriver ctl 10 (the audio server's position query after a volume step): one armed step, if any
EXPORT_C void TotoroSndVolumeConfirm()
	{
	if (VolKeys != 2)
		return;
	const TUint32 now = NKern::TickCount();
	TInt step = 0, level = 0;
	TInt irq = NKern::DisableAllInterrupts();
	if (VolDir && (VolHeld || (VolArmed > 0 && (TInt)(now - VolDeadline) <= 0)))
		{
		step = VolDir;
		if (VolHeld)
			VolHeldSteps++;
		if (VolArmed > 0)
			VolArmed--;
		level = VolApply(step);
		}
	NKern::RestoreInterrupts(irq);
	if (step)
		Kern::Printf("totoro audio: volume %d/10 (confirmed)", level);
	}

// ---- optional boot self-test (board config audio.test=1)

static NTimer* AudioTestTimer;
static TInt AudioTestStep;
static void AudioTestTimerFn(TAny*)
	{
	TInt irq = NKern::DisableAllInterrupts();
	TotoroSndBeep(1000, 700, 96);
	NKern::RestoreInterrupts(irq);
	if (++AudioTestStep < 2)
		AudioTestTimer->Again(NKern::TimerTicks(1000));
	}

// Reboot chord (called from TotoroWifiReport): the last KAuHist stream starts, oldest first. A stream still
// playing shows its live counters and "playing".
void TotoroAudioReport()
	{
	const TUint32 n = AuCount < (TUint32)KAuHist ? AuCount : (TUint32)KAuHist;
	Kern::Printf("AU R: %d streams since boot (highest slot %d), master %d, volume %d/10, hw %s, route %x",
				 AuCount, AuMaxSlot, SndMaster, VolLevel, HwActive ? "on" : "off", SndRoute);
	for (TUint32 j = AuCount - n; j < AuCount; j++)
		{
		const TInt idx = (TInt)(j % KAuHist);
		TInt irq = NKern::DisableAllInterrupts();
		SAuRec a = AuHist[idx];
		TBool live = EFalse;
		if (a.iSlot < KSndSlots && AuSlotRec[a.iSlot] == idx)
			{
			live = ETrue;
			a.iFrames = Slots[a.iSlot].iFrames;
			a.iGain = Slots[a.iSlot].iGain;
			}
		NKern::RestoreInterrupts(irq);
		Kern::Printf("AU R: %d ms slot %d %dHz %dch fmt %d class %d gain %d %s: written %d B, played %d frames, peak %d, %s %d ms",
					 a.iMs, a.iSlot, a.iRate, a.iCh, a.iFmt, a.iClass, a.iGain, a.iOk ? "ok" : "REJECTED", a.iWritten,
					 (TUint32)a.iFrames, a.iPeak, live ? "playing, started" : "stopped at", live ? a.iMs : a.iStopMs);
		}
	// loudness timeline, the last 120 s in lines of 60 ('.' off, '0' silent, '1'..'f' level)
	const TUint32 now = SyborgInterrupt::TickCount >> 10;
	const TUint32 first = now >= 119 ? now - 119 : 0;
	for (TUint32 s0 = first; s0 <= now; s0 += 60)
		{
		char line[61];
		TInt len = 0;
		for (TUint32 s = s0; s < s0 + 60 && s <= now; s++)
			{
			const TInt i = (TInt)(s % KAuSecs);
			const TUint8 lv = AuSecLevel[i];
			line[len++] = AuSecStamp[i] != s + 1 ? '.' : (char)(lv < 10 ? '0' + lv : 'a' + lv - 10);
			}
		line[len] = 0;
		Kern::Printf("AU R: loudness from %d s: %s", s0, line);
		}
	}

void TotoroAudioInit()
	{
	for (TInt k = 0; k < KSndSlots; k++)
		{
		Slots[k].iGain = 256;
		Slots[k].iChannels = 2;
		Slots[k].iRate = KOutRate;
		AuSlotRec[k] = -1;
		}
	HeadsetEnabled = BoardConfigIntValue("audio.headset", 1) != 0;
	HeadsetIn = HeadsetEnabled && ReadHeadsetPin();
	HeadsetLastRaw = HeadsetIn;
	TotoroModemSetHeadset(HeadsetIn);	// kept until the modem core is up (TotoroModemInit applies it)
	HwDfc = new TDfc(&HwDfcFn, NULL, Kern::DfcQue0(), 1);	// serialised with EINPUT on I2C1
	VolKeys = BoardConfigIntValue("audio.volkeys", 2);
	PeakLog = BoardConfigIntValue("audio.peak", 0) != 0;
	if (PeakLog)
		PeakDfc = new TDfc(&PeakDfcFn, NULL, Kern::DfcQue0(), 2);
	if (BoardConfigIntValue("audio.test", 0) == 1)
		{
		AudioTestStep = 0;
		AudioTestTimer = new NTimer(&AudioTestTimerFn, NULL);
		if (AudioTestTimer)
			AudioTestTimer->OneShot(NKern::TimerTicks(10000));
		}
	}
