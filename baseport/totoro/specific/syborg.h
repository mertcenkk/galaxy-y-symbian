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
* Description:
*
*/

#ifndef __SYBORG_H__
#define __SYBORG_H__

#include <e32const.h>
#include <platform.h>
#include <e32hal.h>
#include <assp.h>
#include <kern_priv.h>
#include <mmboot.h>     // KPrimaryIOBase

#ifndef __SYBORG__
#define __SYBORG__
#endif

// totoro (BCM21553): linear I/O slots in bootstrap GetHwBanks order
// (bootstrap/totoro.inc KHwLinBase*). Physical addresses in comments.
const TUint KHwBasePeripherals  = KPrimaryIOBase;
const TUint KHwLinSeparation	= 0x1000;

// Nanokernel tick: GPT channel 1 at 32768 Hz with reload 32 = 976.5625 us.
const TInt KMsTickPeriod	= 977;

const TUint KHwBaseIntc			= KHwBasePeripherals + 0x00*KHwLinSeparation;	// 0x08810000
const TUint KHwBaseGpt			= KHwBasePeripherals + 0x01*KHwLinSeparation + 0x100;	// 0x08830100
const TUint KHwBaseUartA		= KHwBasePeripherals + 0x02*KHwLinSeparation;	// 0x08820000
const TUint KHwBaseLcdc			= KHwBasePeripherals + 0x03*KHwLinSeparation;	// 0x08030000
const TUint KHwBaseClkPwr		= KHwBasePeripherals + 0x04*KHwLinSeparation;	// 0x08140000
const TUint KHwBaseSysCfg		= KHwBasePeripherals + 0x05*KHwLinSeparation;	// 0x08880000
const TUint KHwBaseWdt2			= KHwBasePeripherals + 0x06*KHwLinSeparation + 0x10;	// 0x088A0010
const TUint KHwBaseSoftRst		= KHwBasePeripherals + 0x07*KHwLinSeparation;	// 0x088E0000
const TUint KHwBaseSdio3		= KHwBasePeripherals + 0x08*KHwLinSeparation;	// 0x08400000
const TUint KHwBaseGpio			= KHwBasePeripherals + 0x09*KHwLinSeparation;	// 0x088CE000
const TUint KHwBaseScratch		= KHwBasePeripherals + 0x0A*KHwLinSeparation;	// 0x28000000, 64K

// INTC: three banks of 32 (bank 2 at +0x180, not +0x200)
const TUint KHoIntcImr		= 0x00;		// enable
const TUint KHoIntcIcr		= 0x08;		// clear (write 1)
const TUint KHoIntcImsr		= 0x0C;		// masked status
const TUint KIntcBank[3]	= { 0x000, 0x100, 0x180 };

// GPT (plat-bcmap/gpt.c): ISR at +0, then per channel n CSR/RELOAD/VALUE at 0x10*n + 4/8/C
#define KHoGptCsr(n)		(0x10*(n) + 0x04)
#define KHoGptReload(n)		(0x10*(n) + 0x08)
#define KHoGptValue(n)		(0x10*(n) + 0x0C)
const TUint KGptCsrEn		= 0x80000000;
const TUint KGptCsrIntEn	= 0x08000000;
const TUint KGptCsrPwrOn	= 0x01000000;
const TUint KGptCsrIntFlag	= 0x00000001;	// write 1 to clear
const TUint KGptTickChannel	= 1;
const TUint KGptFastCounterChannel = 0;		// free-running, started by the bootstrap

// UART-A: 8250, 4-byte stride, byte access
const TUint KHoUartThr		= 0x00;
const TUint KHoUartLsr		= 0x14;
const TUint KUartLsrThre	= 0x20;

// Watchdog 2 (Linux's): one register, every write reloads
const TUint KWdtCrEn		= 0x8000;
const TUint KWdtCrSrstEn	= 0x4000;
const TUint KWdtTimeoutS	= 10;

// Soft reset + reboot mode for the bootloader (mach/system.h)
const TUint KSoftRstSoftRst	= 0x08;
const TUint KHoInform3		= 0x4010;	// in scratch RAM
const TUint KRebootRecovery	= 0x12345674;

// Log ring in scratch RAM (assp-bcm21553 BCM_LOG_*): header { magic, chars written }
const TUint KHoLogHdr		= 0x5100;
const TUint KHoLogData		= 0x1000;
const TUint KLogSize		= 0x2000;
const TUint KLogMagic		= 0x31474F4C;	// "LOG1"

// Interrupt ids = BCM21553 INTC lines (mach/irqs.h); 96..159 are GPIO (not yet)
enum TSyborgInterruptId
{
	EIntUartA = 2,
	EIntKeypad = 5,
	EIntGpt = 11,			// all GPT channels
	EIntSdio1 = 27,
	EIntSdio3 = 57,
	EIntLcdTear = 83,
	EIntIpcA2C = 94,
	EIntIpcC2A = 95,
	EIntTimer1 = EIntGpt		// Syborg name kept for shared code
};

// Timer Mode
const TUint KPeriodic			= 0x0;
const TUint KOneShot		    = 0x1;

class TSyborg
{
public:
	// generic enums
	enum TState
	{
		EEnable,
		EDisable
	};
	enum TLock
	{
		ELocked=0,
		EUnlocked=0xA05F
	};
    enum TTimerMode
	{
	  ETimerModePeriodic=KPeriodic,
	  ETimerModeOneShot=KOneShot,
	};
public:
    // Initialisation of class
	static void Init3();

    // Accessor methods for timers 
	IMPORT_C static void EnableTimerInterrupt(TUint aTimerBase);                    // Enable the timer interrupt
	IMPORT_C static void DisableTimerInterrupt(TUint aTimerBase);                   // Disable the timer interrupt
    IMPORT_C static void SetTimerLoad(TUint aTimerBase, TUint32 aValue);			// Set the starting count value for a timer
    IMPORT_C static TUint TimerLoad(TUint aTimerBase);							    // Read the load register (starting count value)
    IMPORT_C static TUint TimerValue(TUint aTimerBase);							    // Read the actual timer value
    IMPORT_C static void ClearTimerInt(TUint aTimerBase); 						    // Clear the timer interrupt
    IMPORT_C static TBool IsTimerEnabled(TUint aTimerBase);						    // Enquire as to whether the timer is enabled
    IMPORT_C static void EnableTimer(TUint aTimerBase, TState aState);			    // Enable/disable the timer (start/stop it running)
    IMPORT_C static TTimerMode TimerMode(TUint aTimerBase);						    // Find out what mode the timer is running in
    IMPORT_C static void SetTimerMode(TUint aTimerBase, TTimerMode aValue);		    // Set the timer mode (periodic or free running)
	
    // Accessor methods for interrupts
    IMPORT_C static void  EnableInt(TUint anId);					
    IMPORT_C static void  DisableInt(TUint anId);					
        
	IMPORT_C static TInt VideoRamSize();
	IMPORT_C static TPhysAddr VideoRamPhys();
	IMPORT_C static TPhysAddr VideoRamPhysSecure();

	// Debug Port Specific
	IMPORT_C static TUint32 DebugPortAddr();
	IMPORT_C static void MarkDebugPortOff();
};

static inline TUint32 ReadReg(TUint32 base, TUint aReg)
{
  return *(volatile TUint32 *)(base + (aReg << 2));
}

static inline void WriteReg(TUint32 base, TUint aReg, TUint32 aVal)
{
  *(volatile TUint32*)(base + (aReg<<2)) = aVal;
}

// totoro: byte-offset register accessors (BCM registers are not word-indexed)
static inline TUint32 Reg32(TUint32 aAddr)
{
  return *(volatile TUint32*)aAddr;
}
static inline void SetReg32(TUint32 aAddr, TUint32 aVal)
{
  *(volatile TUint32*)aAddr = aVal;
}
static inline TUint8 Reg8(TUint32 aAddr)
{
  return *(volatile TUint8*)aAddr;
}
static inline void SetReg8(TUint32 aAddr, TUint8 aVal)
{
  *(volatile TUint8*)aAddr = aVal;
}

// totoro: variant diagnostics in the scratch-RAM breadcrumb (assp-bcm21553
// CRUMB_* layout, words 32..39; read with "kexec_stub peek 28005080").
enum TVarCrumb
{
	EVarCrumbMagic = 32,		// 0x56415231 "VAR1" once Init1 ran
	EVarCrumbTicks,				// nanokernel ticks
	EVarCrumbIrqs,				// IrqDispatch calls
	EVarCrumbLastImsr0,			// IMSR bank 0 at the last dispatch
	EVarCrumbIdle,				// Syborg::Idle entries
	EVarCrumbKicks,				// watchdog kicks
	EVarCrumbTickCsr,			// GPT1 CSR after Init3
	EVarCrumbImr0,				// INTC IMR bank 0 after Init3
	EVarCrumbFrames				// 40: frames pushed to the panel (LCD.DLL)
};
const TUint KHoCrumb = 0x5000;
static inline void VarCrumb(TInt aIdx, TUint32 aVal)
{
	SetReg32(KHwBaseScratch + KHoCrumb + 4*aIdx, aVal);
}
static inline void VarCrumbInc(TInt aIdx)
{
	TUint32 a = KHwBaseScratch + KHoCrumb + 4*aIdx;
	SetReg32(a, Reg32(a) + 1);
}

#endif  // __SYBORG_H__
