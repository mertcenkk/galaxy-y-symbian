/*
* Copyright (c) 2009 Nokia Corporation and/or its subsidiary(-ies).
* All rights reserved.
* This component and the accompanying materials are made available
* under the terms of the License "Eclipse Public License v1.0"
* which accompanies this distribution, and is available
* at the URL "http://www.eclipse.org/legal/epl-v10.html".
*
* Initial Contributors:
* Nokia Corporation - initial contribution.
*
* Contributors:
*
* Description: Syborg interrupt control and dispatch
*
*/

#include <syborg_priv.h>

SInterruptHandler SyborgInterrupt::Handlers[KNumSyborgInts];
TUint32 SyborgInterrupt::TickCount;
volatile TUint32 SyborgInterrupt::VirtLevel;
volatile TUint32 SyborgInterrupt::VirtEnabled;
volatile TUint32 SyborgInterrupt::VirtPulse;

// WSERV's screen updates from d_display to LCD.DLL (see syborg.h)
static TTotoroFbUpdateFn FbUpdateFn;
EXPORT_C void TotoroFbRegister(TTotoroFbUpdateFn aFn)
	{
	FbUpdateFn = aFn;
	}
EXPORT_C TBool TotoroFbUpdate(TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	TTotoroFbUpdateFn fn = FbUpdateFn;
	if (!fn)
		return EFalse;
	(*fn)(aX0, aY0, aX1, aY1);
	return ETrue;
	}

// For drivers outside the variant (LCD.DLL's vsync, EINPUT's pointer): 0 lowers a virtual
// line, 1 raises it (level), 2 pulses it (dispatched once if enabled, like an edge).
EXPORT_C void TotoroVirtualIrq(TInt aId, TInt aMode)
{
	if (aId < KFirstVirtualInt || aId >= KNumSyborgInts)
		return;
	if (aMode == 2)
	{
		TInt irq = NKern::DisableAllInterrupts();
		SyborgInterrupt::VirtPulse |= 1u << (aId - KFirstVirtualInt);
		NKern::RestoreInterrupts(irq);
	}
	else
		SyborgInterrupt::SetVirtual(aId, aMode != 0);
}

// A virtual interrupt's line, set by software (the modem core's set_irq). It is
// level-triggered like the INTC lines: dispatched while high and enabled, on the
// next IRQ entry (the 1 ms tick at the latest).
void SyborgInterrupt::SetVirtual(TInt aId, TBool aLevel)
{
	TUint32 bit = 1u << (aId - KFirstVirtualInt);
	TInt irq = NKern::DisableAllInterrupts();
	VirtLevel = aLevel ? (VirtLevel | bit) : (VirtLevel & ~bit);
	NKern::RestoreInterrupts(irq);
}

// totoro: BCM21553 INTC. Mask and clear every source in all three banks
// (Linux or the bootloader may have left some enabled).
void SyborgInterrupt::DisableAndClearAll()
{
	for (TInt b = 0; b < 3; b++)
	{
		SetReg32(KHwBaseIntc + KIntcBank[b] + KHoIntcImr, 0);
		SetReg32(KHwBaseIntc + KIntcBank[b] + KHoIntcIcr, 0xFFFFFFFFu);
	}
}

void SyborgInterrupt::Init1()
{
	__KTRACE_OPT(KBOOT,Kern::Printf("SyborgInterrupt::Init1() [totoro BCM21553 INTC]"));
	for(TUint i = 0; i < KNumSyborgInts; i++)
	{
		Handlers[i].iPtr = (TAny*)i;
		Handlers[i].iIsr = Spurious;
	}
	DisableAndClearAll();
	// qembian stand-in virtual device pages (syborg.h): zero, whatever Linux left
	for (TUint o = KHoVirtualPagesStart; o < KHoVirtualPagesEnd; o += 4)
		SetReg32(KHwBaseScratch + o, 0);
	for (TInt i = EVarCrumbMagic + 1; i <= EVarCrumbImr0; i++)
		VarCrumb(i, 0);
	for (TInt i = 54; i <= 58; i++)		// modem self-test, start-up milestones (assp.cpp)
		VarCrumb(i, 0);
	VarCrumb(EVarCrumbMagic, 0x56415231);
	Arm::SetIrqHandler((TLinAddr)SyborgInterrupt::IrqDispatch);
	Arm::SetFiqHandler((TLinAddr)SyborgInterrupt::FiqDispatch);
}

// IRQ dispatcher, called by the kernel's IRQ entry with r0-r3, r12 and the
// return address saved; an AAPCS function preserves r4-r11 as required.
// Level-triggered as in Linux (plat-bcmap/irq.c): the ISR clears its
// source, then the INTC line is cleared through ICR.
void SyborgInterrupt::IrqDispatch()
{
	VarCrumbInc(EVarCrumbIrqs);
	VarCrumb(EVarCrumbLastImsr0, Reg32(KHwBaseIntc + KHoIntcImsr));
	for (TInt b = 0; b < 3; b++)
	{
		TUint32 st = Reg32(KHwBaseIntc + KIntcBank[b] + KHoIntcImsr);
		while (st)
		{
			TUint bit = 31 - __builtin_clz(st & (0u - st));	// lowest pending line (CLZ)
			TUint id = (TUint)(b << 5) + bit;
			st &= ~(1u << bit);
			SInterruptHandler& h = Handlers[id];
			(*h.iIsr)(h.iPtr);
			SetReg32(KHwBaseIntc + KIntcBank[b] + KHoIntcIcr, 1u << bit);
		}
	}
	// virtual lines: each high and enabled one once per IRQ entry (its ISR
	// normally disables it and a DFC re-enables it after draining)
	TUint32 v = (VirtLevel | VirtPulse) & VirtEnabled;
	VirtPulse &= ~v;
	while (v)
	{
		TUint bit = 31 - __builtin_clz(v & (0u - v));
		v &= ~(1u << bit);
		SInterruptHandler& h = Handlers[KFirstVirtualInt + bit];
		(*h.iIsr)(h.iPtr);
	}
}

// Nanokernel tick (GPT channel 1, IRQ 11, shared by all GPT channels):
// clear the channel flag, kick the watchdog about once a second, tick.
void SyborgInterrupt::MsTimerTick(TAny* aPtr)
{
	TUint32 gpt = KHwBaseGpt;
	SetReg32(gpt + KHoGptCsr(KGptTickChannel),
			 Reg32(gpt + KHoGptCsr(KGptTickChannel)) | KGptCsrIntFlag);
	VarCrumb(EVarCrumbTicks, ++TickCount);
	TotoroAudioTick();
	PerfSample();
	if ((TickCount & 1023) == 0)
		KickWatchdog();
	if (TickCount % 30720 == 0)		// every 30 s (the log ring keeps only 8 KB)
		PerfReport();
	((NTimerQ*)aPtr)->Tick();
}

// E1 bring-up: stop kicking after ~2 min of ticks, so even a
// fully working boot ends in a watchdog reset into CWM with the log ring
// intact, instead of needing a battery pull that would wipe it.
// Board config totoro.run_s=0 sets RunTicks=0 (unlimited; WDT still catches hangs).
const TUint32 KE1RunTicks = 120 * 1024;	// default 2 minutes; board config totoro.run_s overrides
TUint32 SyborgInterrupt::RunTicks = KE1RunTicks;

void SyborgInterrupt::KickWatchdog()
{
	if (RunTicks && TickCount >= RunTicks)
	{
		if (TickCount == RunTicks)
			{
			char cfg[80];
			BoardConfigCopy(cfg, sizeof(cfg));
			Kern::Printf("totoro: board config at end [%s]", cfg);
			Kern::Printf("totoro E1: %d ticks, stopping watchdog kicks -> reset", TickCount);
			}
		return;
	}
	SetReg32(KHwBaseWdt2, KWdtCrEn | KWdtCrSrstEn | KWdtTimeoutS);	// 1 Hz clock; any write reloads
	VarCrumbInc(EVarCrumbKicks);
}

// Where the time goes: a 1 MHz free-running GPT channel; idle time is summed around WFI
// (Syborg::Idle), LCD.DLL sums its panel pushes; every 10 s a line and crumbs 62/63.
void SyborgInterrupt::PerfInit()
{
	TUint32 gpt = KHwBaseGpt;
	SetReg32(gpt + KHoGptReload(KGptPerfChannel), 0xFFFFFFFFu);
	SetReg32(gpt + KHoGptCsr(KGptPerfChannel), KGptCsrEn | KGptCsrPwrOn | KGptCsrClkSel1);
	for (TInt i = KCrumbClkMode; i <= KCrumbLcdPm; i++)
		VarCrumb(i, 0);
	VarCrumb(KCrumbClkMode, Reg32(KHwBaseClkPwr) & 0xF);
}

// Sampling profiler: at each tick, the thread the tick interrupted; the top ones every 10 s.
const TInt KProfSlots = 48;
static NThread* ProfThread[KProfSlots];
static TUint32 ProfHits[KProfSlots];
static TUint32 ProfOther;
// names copied while the thread runs (it may have exited by the report)
static TBuf8<48> ProfName[KProfSlots];

// ISR-safe: the raw name buffers (DObject::Name takes a lock); the thread is running, so alive
static void ProfAppend(TDes8& aOut, DObject* aObj, TInt aMax)
{
	HBuf* b = aObj ? aObj->NameBuf() : NULL;
	if (!b)
		return;
	TInt n = Min(Min(b->Length(), aMax), aOut.MaxLength() - aOut.Length());
	for (TInt i = 0; i < n; i++)
		aOut.Append((TUint8)(*b)[i]);
}

static void ProfNameOf(NThread* aT, TDes8& aName)
{
	DThread* dt = _LOFF(aT, DThread, iNThread);
	aName.Zero();
	ProfAppend(aName, dt->iOwningProcess, 22);
	aName.Append(_L8("::"));
	ProfAppend(aName, dt, 24);
}

void SyborgInterrupt::PerfSample()
{
	NThread* t = NKern::CurrentThread();
	for (TInt i = 0; i < KProfSlots; i++)
	{
		if (ProfThread[i] == t)
		{
			++ProfHits[i];
			return;
		}
		if (!ProfThread[i])
		{
			ProfThread[i] = t;
			ProfHits[i] = 1;
			ProfNameOf(t, ProfName[i]);
			return;
		}
	}
	++ProfOther;
}

static void ProfReport()
{
	TUint32 total = ProfOther;
	for (TInt i = 0; i < KProfSlots; i++)
		total += ProfHits[i];
	for (TInt n = 0; n < 3 && total; n++)
	{
		TInt best = -1;
		for (TInt i = 0; i < KProfSlots; i++)
			if (ProfThread[i] && ProfHits[i] && (best < 0 || ProfHits[i] > ProfHits[best]))
				best = i;
		if (best < 0)
			break;
		Kern::Printf("totoro prof: %d.%d%% %S", ProfHits[best] * 1000 / total / 10, ProfHits[best] * 1000 / total % 10,
					 &ProfName[best]);
		ProfHits[best] = 0;
	}
	for (TInt i = 0; i < KProfSlots; i++)
	{
		ProfThread[i] = NULL;
		ProfHits[i] = 0;
	}
	ProfOther = 0;
}

void SyborgInterrupt::PerfReport()		// tick ISR, every 10 s
{
	ProfReport();
	static TUint32 lastUs, lastIdle, lastLcd, lastLog, lastFrames;
	const volatile TUint32* crumbs = (const volatile TUint32*)(KHwBaseScratch + KHoCrumb);
	TUint32 now = TotoroPerfUs(), idle = crumbs[KCrumbIdleUs], lcd = crumbs[KCrumbLcdUs];
	TUint32 log = *(const volatile TUint32*)(KHwBaseScratch + KHoLogHdr + 4), frames = crumbs[EVarCrumbFrames];
	TUint32 span = now - lastUs;
	if (lastUs && span)
	{
		TUint32 idlePm = (TUint32)((TUint64)(idle - lastIdle) * 1000 / span);
		TUint32 lcdPm = (TUint32)((TUint64)(lcd - lastLcd) * 1000 / span);
		VarCrumb(KCrumbIdlePm, idlePm);
		VarCrumb(KCrumbLcdPm, lcdPm);
		Kern::Printf("totoro perf: idle %d.%d%%, LCD push %d.%d%% (%d frames, %d us each), log %d chars/s, clock mode %x",
					 idlePm / 10, idlePm % 10, lcdPm / 10, lcdPm % 10, frames - lastFrames,
					 frames != lastFrames ? (lcd - lastLcd) / (frames - lastFrames) : 0,
					 (TUint32)((TUint64)(log - lastLog) * 1000000 / span), crumbs[KCrumbClkMode]);
	}
	lastUs = now; lastIdle = idle; lastLcd = lcd; lastLog = log; lastFrames = frames;
}

void SyborgInterrupt::Init3()
{
	PerfInit();
	__KTRACE_OPT(KHARDWARE,Kern::Printf("SyborgInterrupt::Init3()"));
}

void SyborgInterrupt::Spurious(TAny* anId)
{
	// Handle an unexpected interrupt
	Kern::Fault("SpuriousInt", (TInt)anId);
}

EXPORT_C TInt Interrupt::Bind(TInt anId, TIsr anIsr, TAny* aPtr)
{
  __KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::Bind(anId=%d anIsr=0x%X aPtr=0x%X)",anId,anIsr,aPtr));
	if((anId >= 0) && ((TUint)anId < KNumSyborgInts))
	{
		SInterruptHandler& h = SyborgInterrupt::Handlers[anId];
		TInt irq = NKern::DisableAllInterrupts();
        TInt r;
		if(h.iIsr != SyborgInterrupt::Spurious)
		{
            r = KErrInUse;
	    }
		else
		{
    	    h.iPtr = aPtr;
	    	h.iIsr = anIsr;
            r = KErrNone;
		}
		NKern::RestoreInterrupts(irq);
		return r;
	}
	return KErrArgument;
}

EXPORT_C TInt Interrupt::Unbind(TInt anId)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::Unbind(%d)",anId));
	if((anId >= 0) && ((TUint)anId < KNumSyborgInts))
	{
		SInterruptHandler& h = SyborgInterrupt::Handlers[anId];
		TInt irq = NKern::DisableAllInterrupts();
    	TInt r;
		if(h.iIsr == SyborgInterrupt::Spurious)
		{
			r = KErrGeneral;
		}
		else
		{
            // Reset pointer to handler back to default
			h.iPtr = (TAny*)anId;
			h.iIsr = SyborgInterrupt::Spurious;	
			// Disable the interrupt
			TSyborg::DisableInt(anId);
			r = KErrNone;
        }
		NKern::RestoreInterrupts(irq);
    	return r;
	}
	return KErrArgument;
}

EXPORT_C TInt Interrupt::Enable(TInt anId)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::Enable(%d)",anId));
	if((anId >= 0) && ((TUint)anId < KNumSyborgInts))
	{
		if(SyborgInterrupt::Handlers[anId].iIsr == SyborgInterrupt::Spurious)
		{
	        return KErrNotReady;
		}
		else
		{
		  TSyborg::EnableInt(anId);
		  return KErrNone;
		}
	}
	return KErrArgument;
}

EXPORT_C TInt Interrupt::Disable(TInt anId)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::Disable(%d)",anId));
	if((anId >= 0) && ((TUint)anId < KNumSyborgInts))
	{
	  TSyborg::DisableInt(anId);
	  return KErrNone;
	}
	return KErrArgument;
}

EXPORT_C TInt Interrupt::Clear(TInt anId)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::Clear(%d)",anId));
	if((anId >= 0) && ((TUint)anId < KNumSyborgInts))
	{
		if ((TUint)anId < (TUint)KNumHwInts)	// virtual lines: level set by their source
			SetReg32(KHwBaseIntc + KIntcBank[anId >> 5] + KHoIntcIcr, 1u << (anId & 31));
        return KErrNone;
	}
	return KErrArgument;
}

EXPORT_C TInt Interrupt::SetPriority(TInt anId, TInt aPriority)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Interrupt::SetPriority(anId=%d aPriority=0x%X)",anId,aPriority));
	return KErrNotSupported;
}

