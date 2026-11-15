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
* symbian-s5360: totoro (BCM21553) timer and interrupt accessors.
*
* Description:
*
*/

#include <syborg_priv.h>

//#define DEBUG
#ifdef DEBUG
#define __DEBUG_PRINT(format...)    Kern::Printf(format)
#else
#define __DEBUG_PRINT(format...)    __KTRACE_OPT(KBOOT,Kern::Printf(format))
#endif

// totoro: a "timer base" is the register block of one GPT channel,
// KHwBaseGpt + 0x10*n: CSR at +4, RELOAD at +8, VALUE at +0xC (gpt.c).
static inline TUint32 Csr(TUint aTimerBase)    { return aTimerBase + 0x04; }
static inline TUint32 Reload(TUint aTimerBase) { return aTimerBase + 0x08; }
static inline TUint32 Value(TUint aTimerBase)  { return aTimerBase + 0x0C; }

void TSyborg::Init3()
{
}

EXPORT_C void TSyborg::SetTimerLoad(TUint aTimerBase, TUint32 aValue)
{
	SetReg32(Reload(aTimerBase), aValue);
}

EXPORT_C TUint TSyborg::TimerLoad(TUint aTimerBase)
{
	return Reg32(Reload(aTimerBase));
}

EXPORT_C TUint TSyborg::TimerValue(TUint aTimerBase)
{
	return Reg32(Value(aTimerBase));
}

EXPORT_C void TSyborg::ClearTimerInt(TUint aTimerBase)
{
	SetReg32(Csr(aTimerBase), Reg32(Csr(aTimerBase)) | KGptCsrIntFlag);	// W1C
}

EXPORT_C TBool TSyborg::IsTimerEnabled(TUint aTimerBase)
{
	return (Reg32(Csr(aTimerBase)) & KGptCsrEn) != 0;
}

EXPORT_C void TSyborg::EnableTimerInterrupt(TUint aTimerBase)
{
	SetReg32(Csr(aTimerBase), Reg32(Csr(aTimerBase)) | KGptCsrIntEn);
}

EXPORT_C void TSyborg::DisableTimerInterrupt(TUint aTimerBase)
{
	SetReg32(Csr(aTimerBase), Reg32(Csr(aTimerBase)) & ~(KGptCsrIntEn | KGptCsrIntFlag));
}

// 32 kHz clock (neither CLKSEL bit), powered; the counter reloads by itself.
EXPORT_C void TSyborg::EnableTimer(TUint aTimerBase, TState aState)
{
	TUint32 csr = Reg32(Csr(aTimerBase)) & ~KGptCsrIntFlag;
	if (aState == EEnable)
		{
		SetReg32(Csr(aTimerBase), csr | KGptCsrPwrOn);
		SetReg32(Csr(aTimerBase), csr | KGptCsrPwrOn | KGptCsrEn);
		}
	else
		SetReg32(Csr(aTimerBase), csr & ~KGptCsrEn);
}

EXPORT_C TSyborg::TTimerMode TSyborg::TimerMode(TUint /*aTimerBase*/)
{
	return ETimerModePeriodic;		// GPT always reloads; one-shot is done in software
}

EXPORT_C void TSyborg::SetTimerMode(TUint /*aTimerBase*/, TTimerMode /*aValue*/)
{
}

// INTC enable bits: read-modify-write with interrupts off
EXPORT_C void TSyborg::EnableInt(TUint anId)
{
	if (anId >= (TUint)KFirstVirtualInt && anId < (TUint)KNumSyborgInts)
	{
		TInt irq = NKern::DisableAllInterrupts();
		SyborgInterrupt::VirtEnabled |= 1u << (anId - KFirstVirtualInt);
		NKern::RestoreInterrupts(irq);
		return;
	}
	if (anId >= (TUint)KNumHwInts)
		return;
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 a = KHwBaseIntc + KIntcBank[anId >> 5] + KHoIntcImr;
	SetReg32(a, Reg32(a) | (1u << (anId & 31)));
	NKern::RestoreInterrupts(irq);
}

EXPORT_C void TSyborg::DisableInt(TUint anId)
{
	if (anId >= (TUint)KFirstVirtualInt && anId < (TUint)KNumSyborgInts)
	{
		TInt irq = NKern::DisableAllInterrupts();
		SyborgInterrupt::VirtEnabled &= ~(1u << (anId - KFirstVirtualInt));
		NKern::RestoreInterrupts(irq);
		return;
	}
	if (anId >= (TUint)KNumHwInts)
		return;
	TInt irq = NKern::DisableAllInterrupts();
	TUint32 a = KHwBaseIntc + KIntcBank[anId >> 5] + KHoIntcImr;
	SetReg32(a, Reg32(a) & ~(1u << (anId & 31)));
	NKern::RestoreInterrupts(irq);
}

// Every debug port number means UART-A on totoro.
EXPORT_C TUint32 TSyborg::DebugPortAddr()
{
	if (Kern::SuperPage().iDebugPort == (TUint32)KNullDebugPort)
		return (TUint32)KNullDebugPort;
	return KHwBaseUartA;
}

EXPORT_C void TSyborg::MarkDebugPortOff()
{
	TheVariant.iDebugPortBase = 0;
}

EXPORT_C TInt TSyborg::VideoRamSize()
{
	return 240*320*4;		// totoro panel, 32 bpp
}

EXPORT_C TPhysAddr TSyborg::VideoRamPhys()
{
	return 0;
}

EXPORT_C TPhysAddr TSyborg::VideoRamPhysSecure()
{
	return 0;
}
