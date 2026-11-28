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
* NTT Docomo, Inc : BUG 1296
*
* Description: implementation of class Syborg
*
*/

#include <syborg_priv.h>
#include <hal_data.h>

#ifdef __EMI_SUPPORT__
#include <emi.h>
#endif

//#define ASSP_DEBUG

#ifdef ASSP_DEBUG
#define __DEBUG_PRINT(format...)    Kern::Printf(format)
#else
#define __DEBUG_PRINT(format...)    __KTRACE_OPT(KBOOT,Kern::Printf(format))
#endif

Syborg* Syborg::Variant=NULL;
// !@!
#if 0
TPhysAddr Syborg::VideoRamPhys;
TPhysAddr Syborg::VideoRamPhysSecure;		// Secure display memory
#endif

GLDEF_D Syborg TheVariant;

// Wait for interrupt idle routine
extern TInt SyborgWFIIdle();

DECLARE_STANDARD_ASSP()

EXPORT_C Asic* VariantInitialise()
{
	return &TheVariant;
}

void Syborg::Idle()
{
	// Use the basic Wait For Interrupt call to idle
	TInt irq = NKern::DisableAllInterrupts();
	VarCrumbInc(EVarCrumbIdle);
#ifdef __EMI_SUPPORT__
	EMI::EnterIdle();
#endif
	TUint32 t0 = TotoroPerfUs();
	SyborgWFIIdle();
	TUint32 a = KHwBaseScratch + KHoCrumb + 4 * KCrumbIdleUs;
	SetReg32(a, Reg32(a) + (TotoroPerfUs() - t0));
#ifdef __EMI_SUPPORT__
	EMI::LeaveIdle();
#endif
	NKern::RestoreInterrupts(irq);
}

TUint32 Syborg::NanoWaitCalibration()
{
	return 3;	// totoro: ARM1136 at 832 MHz, 2 cycles approx 2.4 ns
}

TInt Syborg::VariantHal(TInt aFunction, TAny* a1, TAny* a2)
{
	__KTRACE_OPT(KHARDWARE,Kern::Printf("Syborg::VariantHal(%d, %0x, %0x)",aFunction,a1,a2));

	switch(aFunction)
    {
		case EVariantHalVariantInfo:
		{
			TVariantInfoV01Buf infoBuf;
			TVariantInfoV01& info = infoBuf();
			TUint clock=832000;	// totoro: kHz
			info.iRomVersion = Epoc::RomHeader().iVersion;
    		info.iMachineUniqueId = (TInt64(HALData::EMachineUid_OmapH4)<<32);
   			info.iLedCapabilities = (8<<16) + KLedMaskGreen1;
			info.iProcessorClockInKHz = clock;
			info.iSpeedFactor = clock/25;
			Kern::InfoCopy(*(TDes8*)a1,infoBuf);
			break;
	    }
		case EVariantHalDebugPortSet:
	    {
			TUint32 thePort = (TUint32)a1;
			switch(thePort) // Accept UART(0-3)
		    {
				case 0:
				case 1:
			    case 2:
                case 3:
                {
                    TSyborg::MarkDebugPortOff();           // mark port is not initialised
					Kern::SuperPage().iDebugPort = thePort; // update the super page
                    Syborg::DebugInit();                   // init debug port        
                    break;
                }
				case (TUint32)KNullDebugPort:               // debug output supressed
                {
                    TSyborg::MarkDebugPortOff();           // mark port is not initialised
					Kern::SuperPage().iDebugPort = thePort; // update the super page
					break;
                }
				default:
					return KErrNotSupported;
		    }
			break;
	    }
		case EVariantHalDebugPortGet:
	    {
			TUint32 thePort = Kern::SuperPage().iDebugPort;
			kumemput32(a1, &thePort, sizeof(TUint32));
			break;
	    }
		case EVariantHalSwitches:
	    {
		  TUint32 x = 0; //Register32(KHwBaseSystemReg+KHoRoSystemSw);
			kumemput32(a1, &x, sizeof(x));
			break;
	    }
		case EVariantHalLedMaskSet:
	    {
		  //SetRegister32(KHwBaseSystemReg+KHoRwSystemLed, (TUint32)a1 & 0xFF);
			break;
	    }
		case EVariantHalLedMaskGet:
	    {
		  TUint32 x = 0; //Register32(KHwBaseSystemReg+KHoRwSystemLed);
			kumemput32(a1, &x, sizeof(x));
			break;
	    }
		case EVariantHalCustomRestartReason:
	    {
			// Restart reason is stored in super page
		  TInt x = (Kern::SuperPage().iHwStartupReason); // & KmRestartCustomReasons) >> KsRestartCustomReasons;
			kumemput32(a1, &x, sizeof(TInt));
			break;
	    }
		case EVariantHalCustomRestart:
	    {
            __KERNEL_CAPABILITY_CHECK(
                if(!Kern::CurrentThreadHasCapability(ECapabilityPowerMgmt,
			       __PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EVariantHalCustomRestart")))
				    return KErrPermissionDenied;
            )
			  Kern::Restart(0);
			break;
	    }
		default:
    	{
			return KErrNotSupported;
	    }
    }
	return KErrNone;
}

TPtr8 Syborg::MachineConfiguration()
{
	return TPtr8((TUint8*)&Kern::MachineConfig(),40,40);
}

EXPORT_C Syborg::Syborg()
{
	iDebugPortBase = TSyborg::DebugPortAddr(); // initialised in bootstrap
}

EXPORT_C TMachineStartupType Syborg::StartupReason()
{
	TUint s = Kern::SuperPage().iHwStartupReason;
	__DEBUG_PRINT("Syborg::StartupReason CPU page value 0x%08X", s);
	return EStartupColdReset;
}

// totoro: no RTC driver yet (the BCM21553 RTC sits behind the PMU). The
// kernel falls back to the ROM timestamp, and set-time requests are kept in RAM.
static TInt TotoroTimeOffset;

EXPORT_C void Syborg::Init1()
{
	__DEBUG_PRINT("Syborg::Init1() [totoro]");

	// Enable the CLCD in the System registers
	SyborgInterrupt::Init1();
}

// CPU check (2026-11-17, screen speed work): the live control registers, to tell whether the caches
// and branch prediction are on (they are: SCTLR 0x00c5387f)
static void CpuReport()
	{
	TUint32 sctlr, actlr;
	asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
	asm volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(actlr));
	Kern::Printf("totoro cpu: SCTLR %08x (MMU %d, D-cache %d, branch pred %d, I-cache %d), ACTLR %08x",
				 sctlr, sctlr & 1, (sctlr >> 2) & 1, (sctlr >> 11) & 1, (sctlr >> 12) & 1, actlr);
	// Alignment checking (SCTLR.A, bit 1): the generic bootstrap sets it, so with U (bit 22) every
	// unaligned access faults. The 5800's code (RVCT for ARM1136) may access unaligned data, which ARMv6
	// does in hardware with A clear: ALF (the menu's list view) died of alignment faults (FSR 1) on the
	// phone, never in QEMU. Clear it (board config cpu.align=1 keeps it).
	if ((sctlr & 2) && !BoardConfigIntValue("cpu.align", 0))
		{
		sctlr &= ~2u;
		asm volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(sctlr));
		asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
		Kern::Printf("totoro cpu: alignment checking off, SCTLR %08x", sctlr);
		}
	}

EXPORT_C void Syborg::Init3()
{
	NTimerQ& m = *(NTimerQ*)NTimerQ::TimerAddress();
	m.iRounding = -5;
		
	// totoro: nanokernel tick = GPT channel 1, 32 kHz, reload 32 (IRQ 11)
	const TUint tick = KHwBaseGpt + 0x10*KGptTickChannel;
	TInt r = Interrupt::Bind(EIntGpt,SyborgInterrupt::MsTimerTick,&m);
	if (r != KErrNone)
	{
		Kern::Fault("BindMsTick",r);
	}
	TSyborg::Init3();
	TSyborg::EnableTimer(tick, TSyborg::EDisable);
	TSyborg::ClearTimerInt(tick);
	TSyborg::SetTimerLoad(tick, K1000HzTickMatchLoad);
	TSyborg::EnableTimerInterrupt(tick);
	r = Interrupt::Enable(EIntGpt);
	if (r != KErrNone)
	{
		Kern::Fault("EnbMsTick",r);
	}
	TSyborg::EnableTimer(tick, TSyborg::EEnable);
	SyborgInterrupt::KickWatchdog();
	VarCrumb(EVarCrumbTickCsr, Reg32(tick + 0x04));
	VarCrumb(EVarCrumbImr0, Reg32(KHwBaseIntc + KHoIntcImr));
	Kern::Printf("totoro: GPT1 tick on, %d us", KMsTickPeriod);
	{
	// board config window for qembian stand-ins (written by the boot stub)
	char cfg[100];
	TInt n = BoardConfigCopy(cfg, sizeof(cfg));
	const volatile TUint32* w = (const volatile TUint32*)(KHwSVPPlatformDevice + 0x400);
	VarCrumb(EVarCrumbCfgLen, n | ((TUint8)cfg[0] << 16));
	VarCrumb(EVarCrumbCfgHead, w[0]);
	const volatile TUint8* p = (const volatile TUint8*)w;
	TInt i = n;
	Kern::Printf("totoro: board config [%s%s]", cfg, p[i] ? "..." : "");
	}
	{
	TInt runS = BoardConfigIntValue("totoro.run_s", -1);
	if (runS == 0)
		SyborgInterrupt::RunTicks = 0;		// 0 = unlimited (WDT still guards against hangs)
	else if (runS > 0)
		SyborgInterrupt::RunTicks = (TUint32)runS * 1024;
	if (SyborgInterrupt::RunTicks)
		Kern::Printf("totoro: watchdog run %d s", SyborgInterrupt::RunTicks / 1024);
	else
		Kern::Printf("totoro: watchdog run unlimited");
	}
	{
	TInt r = TotoroModemInit();
	if (r != KErrNone)
		Kern::Printf("totoro modem: init %d", r);
	}
	TotoroAudioInit();
	TotoroAccelInit();
	TotoroBacklightInit();
	TotoroVibraInit();
	TotoroBattInit();
	TotoroBtInit();
	TotoroWifiInit();
	TotoroCpInit();
	TotoroEvTraceInit();
	CpuReport();
	SyborgInterrupt::Init3();

	// !@!
#if 0
	// Allocate physical RAM for video
	TInt vSize = TSyborg::VideoRamSize();

	r = Epoc::AllocPhysicalRam(vSize,Syborg::VideoRamPhys);
	if (r != KErrNone)
	{
		Kern::Fault("AllocVideoRam",r);
	}

	// Allocate physical RAM for secure display
	r = Epoc::AllocPhysicalRam(vSize,Syborg::VideoRamPhysSecure);
	if (r != KErrNone)
	{
		Kern::Fault("AllocVideoRam 2",r);
	}
#endif
	__DEBUG_PRINT("Finished Syborg::Init3()");
}

EXPORT_C void Syborg::DebugInit()
{
	iDebugPortBase = TSyborg::DebugPortAddr();
}

// totoro: scratch-RAM log ring (shared with the boot stub and bootstrap;
// read on the phone with "kexec_stub log"). Survives resets.
void Syborg::LogPutc(TUint aChar)
{
	TUint32 hdr = KHwBaseScratch + KHoLogHdr;
	if (Reg32(hdr) != KLogMagic)
		return;
	TUint32 idx = Reg32(hdr + 4);
	*(volatile TUint8*)(KHwBaseScratch + KHoLogData + (idx & (KLogSize - 1))) = (TUint8)aChar;
	SetReg32(hdr + 4, idx + 1);
}

//
// Output a character to the debug port: log ring + UART-A (bounded wait)
//
// Start-up milestones that must survive the reset (the log ring keeps only the last 8 KB):
// the kernel's "SYBPROP: <thread> sets 101f8766/<key> = <value>" lines (qembian's property
// trace) for the startup category: key 0x41 (system state) and 0x46 (UI phase; 104 = home
// screen, qembian's 5800 [milestones] idle). Crumb words 55..58 (assp-bcm21553 crumb page).
const TInt KCrumbUiPhase = 55, KCrumbUiPhaseSec = 56, KCrumbSysState = 57, KCrumbSysStateSec = 58;
static char MilestoneLine[96];
static TInt MilestoneLen;

static void MilestoneLineDone()
{
	static const char KTag[] = "sets 101f8766/";
	const TInt tl = sizeof(KTag) - 1;
	for (TInt i = 0; i + tl < MilestoneLen; i++)
	{
		TInt k = 0;
		while (k < tl && MilestoneLine[i + k] == KTag[k])
			++k;
		if (k < tl)
			continue;
		TInt j = i + tl, key = 0, value = 0;
		for (; j < MilestoneLen && MilestoneLine[j] != ' '; j++)
			key = key * 16 + (MilestoneLine[j] <= '9' ? MilestoneLine[j] - '0' : (MilestoneLine[j] | 0x20) - 'a' + 10);
		while (j < MilestoneLen && (MilestoneLine[j] == ' ' || MilestoneLine[j] == '='))
			j++;
		for (; j < MilestoneLen && MilestoneLine[j] >= '0' && MilestoneLine[j] <= '9'; j++)
			value = value * 10 + (MilestoneLine[j] - '0');
		TUint32 sec = SyborgInterrupt::TickCount / 1024;
		if (key == 0x46)
		{
			VarCrumb(KCrumbUiPhase, value);
			VarCrumb(KCrumbUiPhaseSec, sec);
		}
		else if (key == 0x41)
		{
			VarCrumb(KCrumbSysState, value);
			VarCrumb(KCrumbSysStateSec, sec);
		}
		return;
	}
}

static void MilestoneSniff(TUint aLetter)
{
	if (aLetter == '\n' || aLetter == '\r')
	{
		if (MilestoneLen > 8 && MilestoneLine[0] == 'S' && MilestoneLine[3] == 'P' && MilestoneLine[6] == 'P')
			MilestoneLineDone();		// "SYBPROP:"
		MilestoneLen = 0;
		return;
	}
	if (MilestoneLen < (TInt)sizeof(MilestoneLine))
		MilestoneLine[MilestoneLen++] = (char)aLetter;
}

EXPORT_C void Syborg::DebugOutput(TUint aLetter)
{
	LogPutc(aLetter);
	MilestoneSniff(aLetter);
	if(!iDebugPortBase)
    {
		DebugInit();
	}
    if(iDebugPortBase != (TUint32)KNullDebugPort)   // supress debug output
    {
		// one try, no waiting: without a serial cable the UART only costs boot
		// time (115200 baud); the log ring above keeps every character
		if (Reg8(iDebugPortBase + KHoUartLsr) & KUartLsrThre)
			SetReg8(iDebugPortBase + KHoUartThr, (TUint8)aLetter);
    }
}

EXPORT_C TInt Syborg::MsTickPeriod()
{
	return KMsTickPeriod;
}

EXPORT_C TInt Syborg::SystemTimeInSecondsFrom2000(TInt& aTime)
{
	TInt sec = 0;
	if (TotoroRtcRead(sec) == KErrNone)
	{
		TotoroTimeOffset = sec;
		aTime = sec;
		return KErrNone;
	}
	aTime = TotoroTimeOffset;
	return TotoroTimeOffset ? KErrNone : KErrNotSupported;
}

EXPORT_C TInt Syborg::SetSystemTimeInSecondsFrom2000(TInt aTime)
{
	TotoroTimeOffset = aTime;
	TotoroRtcWrite(aTime);
	return KErrNone;
}
