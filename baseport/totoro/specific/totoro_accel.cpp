// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): the BMA222 accelerometer, read-only.
// Linux board-totoro.c: BMA222 at I2C address 0x08 on a bit-banged bus (i2c-gpio, SDA GPIO 15,
// SCL GPIO 7, udelay 3). Open-drain style as Linux's i2c-gpio: a line is "high" as an input (the
// pull-up raises it) and "low" as an output driving 0. Registers: 0x00 chip id (0x03), 0x02..0x07
// X/Y/Z (LSB register: bit 0 new data; MSB register: 8-bit signed value, 64 per g at +-2 g).
// Nothing is ever written to the chip: CWM's Linux left it measuring (checked 2026-11-18).

#include <syborg_priv.h>

const TInt KSda = 15, KScl = 7;
const TUint KHoGpioIotr0 = 0x00, KHoGpioGpor0 = 0x10, KHoGpioGpips0 = 0x18;
const TUint8 KBmaAddr = 0x08;
const TInt KHalfUs = 2;						// ~250 kHz (the BMA222 takes 400 kHz)

static void Delay()
	{
	Kern::NanoWait(KHalfUs * 1000);
	}

// pin as input (released, pulled high) or output driving 0
static void Line(TInt aPin, TBool aHigh)
	{
	const TInt irq = NKern::DisableAllInterrupts();
	if (!aHigh)
		SetReg32(KHwBaseGpio + KHoGpioGpor0, Reg32(KHwBaseGpio + KHoGpioGpor0) & ~(1u << aPin));
	TUint32 iotr = Reg32(KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4) & ~(3u << ((aPin & 15) * 2));
	if (!aHigh)
		iotr |= 2u << ((aPin & 15) * 2);	// 10 = output
	SetReg32(KHwBaseGpio + KHoGpioIotr0 + (aPin >> 4) * 4, iotr);
	NKern::RestoreInterrupts(irq);
	}

static TBool Level(TInt aPin)
	{
	return (Reg32(KHwBaseGpio + KHoGpioGpips0) >> aPin) & 1;
	}

// SCL high, waiting for a slave that stretches the clock (up to ~1 ms)
static TBool SclHigh()
	{
	Line(KScl, ETrue);
	for (TInt i = 0; i < 200 && !Level(KScl); i++)
		Delay();
	return Level(KScl);
	}

static TBool Start()
	{
	Line(KSda, ETrue);
	if (!SclHigh())
		return EFalse;
	Delay();
	Line(KSda, EFalse);
	Delay();
	Line(KScl, EFalse);
	Delay();
	return ETrue;
	}

static void Stop()
	{
	Line(KSda, EFalse);
	Delay();
	SclHigh();
	Delay();
	Line(KSda, ETrue);
	Delay();
	}

// one byte out; true if the slave acknowledged
static TBool Out(TUint8 aByte)
	{
	for (TInt b = 7; b >= 0; b--)
		{
		Line(KSda, (aByte >> b) & 1);
		Delay();
		if (!SclHigh())
			return EFalse;
		Delay();
		Line(KScl, EFalse);
		}
	Line(KSda, ETrue);
	Delay();
	if (!SclHigh())
		return EFalse;
	const TBool ack = !Level(KSda);
	Delay();
	Line(KScl, EFalse);
	Delay();
	return ack;
	}

static TUint8 In(TBool aAck)
	{
	TUint8 v = 0;
	Line(KSda, ETrue);
	for (TInt b = 7; b >= 0; b--)
		{
		Delay();
		SclHigh();
		Delay();
		v = (TUint8)((v << 1) | (Level(KSda) ? 1 : 0));
		Line(KScl, EFalse);
		}
	Line(KSda, !aAck);
	Delay();
	SclHigh();
	Delay();
	Line(KScl, EFalse);
	Line(KSda, ETrue);
	Delay();
	return v;
	}

// registers 0x00..0x07 in one combined transaction (repeated start); KErrNone or KErrNotReady
static TInt ReadRegs(TUint8* aBuf, TInt aCount)
	{
	TInt r = KErrNotReady;
	if (Start() && Out((TUint8)(KBmaAddr << 1)) && Out(0x00) && Start() && Out((TUint8)((KBmaAddr << 1) | 1)))
		{
		for (TInt i = 0; i < aCount; i++)
			aBuf[i] = In(i + 1 < aCount);
		r = KErrNone;
		}
	Stop();
	return r;
	}

// Measured on the owner's phone (2026-11-18, tilt test): +X = the phone's left, +Y = its top, +Z = into
// the screen (face up reads -1 g); raw offsets x -2, y -32, z -3 counts (Samsung's own calibration lives
// in EFS, applied by Linux in software; another phone may need other offsets).
const TInt KOffX = -2, KOffY = -32, KOffZ = -3;

// acceleration in mg, offsets removed, on the phone's axes: +x right, +y top, +z out of the screen
// (face up reads +1 g); KErrNone, KErrNotReady (no answer) or KErrNotFound (wrong id)
EXPORT_C TInt TotoroAccelRead(TInt& aX, TInt& aY, TInt& aZ)
	{
	TUint8 b[8];
	const TInt r = ReadRegs(b, 8);
	if (r != KErrNone)
		return r;
	if (b[0] != 0x03)
		return KErrNotFound;
	aX = -((TInt)(TInt8)b[3] - KOffX) * 1000 / 64;		// chip +X = the phone's left
	aY = ((TInt)(TInt8)b[5] - KOffY) * 1000 / 64;
	aZ = -((TInt)(TInt8)b[7] - KOffZ) * 1000 / 64;		// chip +Z = into the screen
	return KErrNone;
	}

// test record (board config accel.trace=1): from 30 s after boot a sample every 2 s,
// kept in scratch RAM that survives the reset (0x28005800: word 0 = 0xACC1 << 16 | samples taken, words
// 1..60 a ring of { x | y << 8 | z << 16 | seconds << 24 }, x/y/z the chip's 8-bit values, 64 per g);
// read from CWM with `kexec_stub peek 28005800` (the log ring is too small for a whole run)
const TUint KHoAccelRec = 0x5800;
const TInt KAccelRing = 60;
static TDfc* TraceDfc;
static NTimer* TraceTimer;
static TInt TraceN;
static void TraceTimerFn(TAny*)
	{
	TraceDfc->Add();
	}
static void TraceDfcFn(TAny*)
	{
	TUint8 b[8];
	const TInt r = ReadRegs(b, 8);
	const TUint32 secs = (TUint32)(NKern::TickCount() / 1024);
	const TUint32 w = r == KErrNone && b[0] == 0x03 ? (b[3] | (b[5] << 8) | (b[7] << 16)) : 0x00808080;
	SetReg32(KHwBaseScratch + KHoAccelRec + 4 * (1 + TraceN % KAccelRing), w | (Min(secs, 255u) << 24));
	++TraceN;
	SetReg32(KHwBaseScratch + KHoAccelRec, 0xACC10000u | (TraceN & 0xFFFF));
	if (TraceN % 10 == 1)
		Kern::Printf("totoro accel: x %d y %d z %d (r %d, id %02x)", (TInt8)b[3], (TInt8)b[5], (TInt8)b[7], r, b[0]);
	TraceTimer->OneShot(NKern::TimerTicks(2000));
	}

void TotoroAccelInit()
	{
	// Cold-boot support (board_sysconfig SYSCFG_SENSORS/SYSTEMINIT): disable BSC3 on GPIO 7/15
	// and mux GPIO 7 so bit-banged I2C reaches the BMA222 without Linux.
	SetReg32(KHwBaseSysCfg + 0x1C, Reg32(KHwBaseSysCfg + 0x1C) & ~(1u << 31));
	SetReg32(KHwBaseSysCfg + 0x2C, Reg32(KHwBaseSysCfg + 0x2C) | (1u << 31));
	if (!BoardConfigIntValue("accel.trace", 0))
		return;
	TraceDfc = new TDfc(&TraceDfcFn, NULL, Kern::DfcQue0(), 1);
	TraceTimer = new NTimer(&TraceTimerFn, NULL);
	if (TraceDfc && TraceTimer)
		{
		SetReg32(KHwBaseScratch + KHoAccelRec, 0xACC10000u);
		TraceTimer->OneShot(NKern::TimerTicks(30000));
		}
	}

// ---- qembian's syborg-sensor registers (_shared/accvector.h), served from the BMA222 ----
// 0 ID (0xc51d0030 once the chip answered), 1..3 X/Y/Z mg, 4 SEQ. Reading SEQ refreshes the vector when
// it is older than 20 ms (one I2C read) and moves SEQ; X/Y/Z come from that cache, so the stand-in's
// SEQ X Y Z SEQ read is consistent. Called in thread context (the stand-in's sample DFC).
const TUint32 KSensorId = 0xc51d0030;
static TInt SenX, SenY = 1000, SenZ;
static TUint32 SenSeq, SenLastTick;
static TInt SenState;						// 0 not tried, 1 present, -1 absent
EXPORT_C TUint32 TotoroSensorRead(TUint aReg)
	{
	const TUint32 now = NKern::TickCount();
	if (SenState == 0 || (aReg == 4 && SenState > 0 && now - SenLastTick >= 20))
		{
		TInt x, y, z;
		const TInt r = TotoroAccelRead(x, y, z);
		if (SenState == 0)
			{
			SenState = r == KErrNone ? 1 : -1;
			Kern::Printf("totoro accel: BMA222 %s (%d)", SenState > 0 ? "present" : "absent", r);
			}
		if (r == KErrNone)
			{
			SenX = x; SenY = y; SenZ = z;
			++SenSeq;
			}
		SenLastTick = now;
		// every 30 s while sampling: proof that the sensor stand-in reads (the log ring is small)
		static TUint32 lastPrint, lastSeq;
		if (now - lastPrint >= 30720)
			{
			Kern::Printf("totoro accel: %d samples in %d s, now x %d y %d z %d mg", SenSeq - lastSeq,
						 (now - lastPrint) / 1024, SenX, SenY, SenZ);
			lastPrint = now;
			lastSeq = SenSeq;
			}
		}
	switch (aReg)
		{
	case 0:	return SenState > 0 ? KSensorId : 0;
	case 1:	return (TUint32)SenX;
	case 2:	return (TUint32)SenY;
	case 3:	return (TUint32)SenZ;
	case 4:	return SenSeq;
	default: return 0;
		}
	}
