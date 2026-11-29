// SPDX-License-Identifier: MIT
// totoro (Samsung GT-S5360, symbian-s5360): the pointer device behind qembian's exyin
// stand-in (src/standins/exyin/exyin.cpp), in place of QEMU's syborg-pointer v2.
// exyin reads its registers through ReadReg/WriteReg(KHwBaseKmiPointer, ...), which
// totoro's syborg.h routes here (a RAM page cannot be a FIFO). EINPUT pushes one
// entry per F760 touch sample (TotoroPointerPush): x, y in host screen units
// (0..0x7FFF across the portrait 360x640 screen), DOWN/UP/MOVE. Each push pulses
// EIntPointer; exyin's ISR drains the queue: LATCH pops the head into X/Y/FLAGS/...

#include <syborg_priv.h>

enum { KRegId = 0, KRegLatch = 1, KRegFifoCount = 2, KRegX = 3, KRegY = 4, KRegZ = 5, KRegButtons = 6,
	   KRegIntEnable = 7, KRegFifoSize = 8, KRegVersion = 9, KRegCaps = 10, KRegSlot = 11, KRegTsLo = 12,
	   KRegTsHi = 13, KRegFlags = 14, KRegStats = 15 };
enum { KFlagDown = 1, KFlagUp = 2, KFlagMove = 4, KFlagCoalesced = 8 };
const TUint32 KPointerId = 0xc51d0006;			// as syborg-pointer (exyin only prints it)
const TInt KFifo = 64;

struct TEntry { TUint32 iX, iY, iFlags, iTs; };
static TEntry Fifo[KFifo];
static TInt Head, Count;
static TEntry Current;
static TUint32 IntEnable, Dropped;

EXPORT_C TUint32 TotoroPointerRead(TUint aReg)
	{
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 v = 0;
	switch (aReg)
		{
	case KRegId:		v = KPointerId; break;
	case KRegFifoCount:	v = Count; break;
	case KRegX:			v = Current.iX; break;
	case KRegY:			v = Current.iY; break;
	case KRegButtons:	v = (Current.iFlags & KFlagUp) ? 0 : 1; break;
	case KRegIntEnable:	v = IntEnable; break;
	case KRegFifoSize:	v = KFifo; break;
	case KRegVersion:	v = 2; break;
	case KRegTsLo:		v = Current.iTs; break;
	case KRegFlags:		v = Current.iFlags; break;
	case KRegStats:		v = Dropped; break;
	default:			break;			// Z, CAPS, SLOT, TS_HI: 0
		}
	NKern::RestoreInterrupts(irq);
	return v;
	}

EXPORT_C void TotoroPointerWrite(TUint aReg, TUint32 aValue)
	{
	TInt irq = NKern::DisableAllInterrupts();
	if (aReg == KRegLatch && Count)
		{
		Current = Fifo[Head];
		Head = (Head + 1) % KFifo;
		--Count;
		}
	else if (aReg == KRegIntEnable)
		IntEnable = aValue & 1;
	NKern::RestoreInterrupts(irq);
	}

// one touch sample: aX, aY 0..0x7FFF on the portrait screen; aFlags DOWN 1, UP 2, MOVE 4
EXPORT_C void TotoroPointerPush(TInt aX, TInt aY, TUint aFlags)
	{
	TInt irq = NKern::DisableAllInterrupts();
	if (Count == KFifo)
		{
		// full: drop the newest queued move if this is one too, else the oldest entry
		TInt last = (Head + Count - 1) % KFifo;
		if ((aFlags & KFlagMove) && (Fifo[last].iFlags & KFlagMove))
			--Count;
		else
			{
			Head = (Head + 1) % KFifo;
			--Count;
			}
		++Dropped;
		}
	TEntry& e = Fifo[(Head + Count) % KFifo];
	e.iX = (TUint32)Min(Max(aX, 0), 0x7FFF);
	e.iY = (TUint32)Min(Max(aY, 0), 0x7FFF);
	e.iFlags = aFlags;
	e.iTs = NKern::TickCount();
	++Count;
	TBool raise = IntEnable != 0;
	NKern::RestoreInterrupts(irq);
	if (raise)
		TotoroVirtualIrq(EIntPointer, 2);
	}
