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

// qembian stand-in compatibility (src/standins): devices that are QEMU models on
// Syborg live in scratch RAM pages on totoro (no hardware behind them).
//  - BoardConfig() reads "key=value;..." at KHwSVPPlatformDevice + 0x400: 0x28006000,
//    written by the boot stub from the kexec chain descriptor (kexec_stub chain ... config).
const TUint KHwSVPPlatformDevice	= KHwBaseScratch + 0x5C00;
//  - d_display's ORIENTATION/PARTIAL registers: a virtual page our LCD driver reads.
const TUint KHwBaseClcd			= KHwBaseScratch + 0x6800;
//  - exyin's pointer registers: only a token, ReadReg/WriteReg route it to totoro_pointer.cpp.
const TUint KHwBaseKmiPointer		= KHwBaseScratch + 0x6C00;
//  - syborg-sensor (qembian _shared/accvector.h): only a token, ReadReg routes it to totoro_accel.cpp
//    (the BMA222 accelerometer).
const TUint KHwBaseSensor		= KHwBaseScratch + 0x7400;
//  - syborg-snd (sybsnd.h): a zero page, so SybSnd::Present() is false (silent audio).
const TUint KHwSVPAudioDevice		= KHwBaseScratch + 0x7000;
//  - d_display probes syborg-gl at KHwBasePeripherals + 0x0F slots = scratch +0x5000
//    (the breadcrumb page): its ID word never matches 0xc51d0011, so no GL.
// Virtual pages zeroed at Init1: 0x6400..0x7FFF (the board config at 0x6000 stays).
const TUint KHoVirtualPagesStart	= 0x6400;
const TUint KHoVirtualPagesEnd	= 0x8000;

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
const TUint KGptCsrClkSel1	= 0x02000000;	// 1 MHz (neither CLKSEL: 32 kHz)
const TUint KGptPerfChannel	= 2;			// 1 MHz free-running, for measurements (Init3)

// Performance counters (crumb words, read after the reset; totoro_perf in interrupts.cpp):
// 59 ARMAHB clock mode at Init3, 60 LCD push us, 61 idle us (running totals),
// 62/63 idle / LCD per mille of the last 10 s window.
enum { KCrumbClkMode = 59, KCrumbLcdUs = 60, KCrumbIdleUs = 61, KCrumbIdlePm = 62, KCrumbLcdPm = 63 };
// microseconds from the 1 MHz GPT channel (it counts down)
static inline TUint32 TotoroPerfUs() { return 0u - *(volatile TUint32*)(KHwBasePeripherals + 0x01*KHwLinSeparation + 0x100 + 0x10*2 + 0x0C); }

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
	// 160.. : virtual interrupts raised by software (SyborgInterrupt::SetVirtual),
	// dispatched on the next IRQ (the 1 ms tick at the latest)
	EIntModem0 = 160,		// qembian fake modem port 0 (ISC channels 0..31, ISA 0..63)
	EIntModem1 = 161,		// port 1 (ISC extension channels 32..63)
	EIntFb = 162,			// d_display's vsync (raised by LCD.DLL, E6d)
	EIntPointer = 163,		// exyin's pointer (raised by EINPUT, E6e)
	EIntTimer1 = EIntGpt		// Syborg name kept for shared code
};

// qembian's fake modem (syborg_modem_core.c) runs in the variant (totoro_modem.cpp).
// KHwBaseModem is only a token: the ISC stand-ins (iscpeer.inl, __TOTORO__)
// reach the two 0x2000 register windows through these calls, never by address.
const TUint KHwBaseModem = 0xC6100000;
extern "C" {
IMPORT_C TUint32 TotoroModemRead(TUint32 aAddr);
IMPORT_C void TotoroModemWrite(TUint32 aAddr, TUint32 aValue);
// native AUDVOC syborg-snd backend (totoro_audio.cpp), reached by aamdaifdriver via sybsnd.h
IMPORT_C TUint32 TotoroSndRead(TUint32 aAddr);
IMPORT_C void TotoroSndWrite(TUint32 aAddr, TUint32 aValue);
// side volume key from EINPUT: +1 / -1 on key down, 0 on key up; returns the output level 0..10
// (audio.volkeys=1 steps at once; the default 2 arms a step that TotoroSndVolumeConfirm applies)
IMPORT_C TInt TotoroSndVolumeStep(TInt aDir);
// aamdaifdriver ctl 10 (the audio server's position query after each volume step the app accepts)
IMPORT_C void TotoroSndVolumeConfirm();
// AAT1401 LCD backlight (totoro_backlight.cpp): LightDrv intensity 0..100% and LCD display power gate
IMPORT_C void TotoroBacklightSet(TInt aPercent);
IMPORT_C void TotoroBacklightDisplay(TBool aOn);
// Shared atomic I2C1 single-byte access (totoro_pmu.cpp: MAX8986 PMU 0x08, audio 0x4D, RTC 0x68)
IMPORT_C TInt TotoroI2c1Read(TUint8 aAddr, TUint8 aReg);
IMPORT_C TBool TotoroI2c1Write(TUint8 aAddr, TUint8 aReg, TUint8 aVal);
// BCM4330 Bluetooth probe result again ("BT R ..." lines), for the reboot chord (totoro_bt.cpp)
IMPORT_C void TotoroBtReport();
// BCM4330 HCI transport over UART-B (totoro_bt.cpp), used by the BC02.LDD stand-in (bt/bc02ldd.cpp).
// Open brings the chip up if needed (powers it, patchram, BD_ADDR: up to ~10 s, thread context only) and
// switches UART-B to interrupts; aNotify is then called from the ISR whenever bytes arrived or the TX ring
// drained, and the LDD reads/writes the rings from its own thread. Plain H4 both ways.
typedef void (*TTotoroBtNotifyFn)(TAny* aPtr);
IMPORT_C TInt TotoroBtOpen(TTotoroBtNotifyFn aNotify, TAny* aPtr);
IMPORT_C void TotoroBtClose();
IMPORT_C TInt TotoroBtRead(TUint8* aBuf, TInt aMax);		// bytes taken from the RX ring
IMPORT_C TInt TotoroBtWrite(const TUint8* aBuf, TInt aLen);	// bytes queued (may be fewer: ring full)
IMPORT_C TInt TotoroBtTxPending();							// bytes not yet in the UART FIFO
// Counters both sides keep, printed by TotoroBtReport. History: the last KBtHistory HCI items, newest last:
// 0x01oooo host command opcode, 0x02oooo vendor command answered by the LDD, 0x04eexxxx event ee where xxxx is
// the opcode for Command Complete/Status, else (status << 8) | detail (Disconnection Complete: reason,
// Encryption Change: on/off, Link Key Notification: key type, Connection Request: link type),
// 0x06000000 H4+ negotiation, 0x07000000 H4+ alive. ACL/SCO data is only counted.
const TInt KBtHistory = 64;
struct STotoroBtStats
	{
	TUint32 iIrqs, iRxBytes, iTxBytes, iRxOverflow, iLsrErrors;
	TUint32 iOpens, iToClient, iFromClient, iVendor, iNegotiations, iAlive, iAcl, iBadType;
	TUint32 iHistory[KBtHistory];
	TUint32 iHistoryPos;
	};
IMPORT_C STotoroBtStats* TotoroBtStats();
// BCM4330 Wi-Fi SDIO1 probe result ("WF R ..." lines), for the reboot chord (totoro_wifi.cpp)
IMPORT_C void TotoroWifiReport();
// BCM4330 Wi-Fi transport (totoro_wifi.cpp), used by the wlanldd.ldd stand-in (wlan/wlanldd.cpp).
// Open brings the chip up if needed (thread context, ~1 s) and starts a 20 ms poller; event (channel 1) and
// data (channel 2) frames go to aRx from the poller's or an ioctl caller's thread, with the BDC header first.
// aRx must only copy and queue (no ioctl from inside it). Ioctl: synchronous CDC ioctl; returns the reply
// length, a negative firmware (BCME) status or a Symbian error.
typedef void (*TTotoroWifiRxFn)(TAny* aPtr, TInt aChannel, const TUint8* aData, TInt aLen);
IMPORT_C TInt TotoroWifiOpen(TTotoroWifiRxFn aRx, TAny* aPtr);
IMPORT_C void TotoroWifiClose();
IMPORT_C TInt TotoroWifiIoctl(TUint32 aCmd, TBool aSet, const TUint8* aIn, TInt aInLen, TUint8* aOut, TInt aOutMax);
IMPORT_C TInt TotoroWifiSendData(const TUint8* aFrame, TInt aLen, TUint8 aPriority);
IMPORT_C TInt TotoroWifiMac(TUint8* aMac);
// Counters wlanldd.ldd keeps, printed by TotoroWifiReport (the LDD's own log lines leave the 8 KB ring)
const TInt KWlanOidLog = 24;
struct STotoroWlanStats
	{
	TUint32 iOpens, iCommands, iIndications, iScans, iScanResults, iScanDup, iScanDropped, iScanBadEvents;
	TInt32 iInitErr, iSetupErr, iScanStartErr;
	TUint32 iScanStatus, iEvents, iBssVersion, iEventVersion, iRxDelivered;
	TUint32 iOidLog[KWlanOidLog];			// OID low byte << 24 | (result & 0xFFFFFF), newest last
	TUint32 iOidPos;
	TUint32 iLddLoads, iPddLoads, iChannels;	// factory installs (User::LoadLogicalDevice/PhysicalDevice), opens
	// the last KWlanScanLog scan OIDs: raw bytes +4..+0x37 (mode, SSID length, first SSID bytes, channel set) and
	// what came of them: channels scanned, results, duplicates, done status (-1 = still running)
	struct SScan
		{
		TUint8 iRaw[16];		// +4 mode (4), +8 SSID len (4), +0x30 channel set (8)
		TUint8 iNch, iResults, iDup, iCh;
		TUint8 iRcpi, iIeFlags;	// first result: RCPI; IE flags: 1=RSN, 2=WPA, 4=rates, 8=DS
		TUint16 iCap, iIeLen, iFrameLen;
		TInt32 iStatus;
		};
	SScan iScanLog[8];
	TUint32 iScanLogPos;
	TUint8 iDirRsn[32];			// RSN IE (0x30) from the last directed scan's first result
	TUint8 iDirRsnLen;
	// Round 2: connect, keys, EAPOL & data (sticky across channel reloads)
	TUint32 iConnects, iDisconnects, iLinkUp, iKeysAdded;
	TInt32 iConnectStatus, iKeyErr;
	TUint32 iEapolTx, iEapolRx, iDataTx, iDataRx, iUserDataEnabled;
	TUint32 iEapolRxOk, iEapolRxArm, iEapolTxAtt, iConnInfo;
	TUint16 iConnIeLen;
	TUint32 iEvLog[8];			// non-escan events: type<<24 | (flags&0xF)<<20 | (status&0xFF)<<12 | (reason&0xFFF)
	TUint32 iEvLogPos;
	TUint8 iEapolRx0[32];		// first 32 bytes of first EAPOL RX frame (DA, SA, 88 8E, EAPOL hdr, key info)
	TUint8 iEapolRx0Tail[32];	// last 32 bytes of first EAPOL RX frame (Key ID, MIC, Key Data Len)
	TUint16 iEapolRx0Len;
	// the first two AddCipherKey OIDs, layout only (no key bytes): cipher +4, index +8, length +0x2c, peer MAC
	// +0x30, default +0x38, a bitmap of which bytes +8..+0x3b are non-zero (bit n = byte 8 + n), our algo, result
	struct SKey
		{
		TUint32 iCipher, iLen, iDefault, iAlgo;
		TUint64 iNonZero;
		TInt32 iResult;
		TUint8 iIdx, iMac[6], iPad;
		};
	SKey iKeyLog[2];
	TUint8 iDataTx0[32];		// first data frame sent after the port opened: DA, SA, EtherType, payload start
	TUint16 iDataTx0Len, iDataTx0Up;
	// 4-way handshake of the last connect (reset by each Connect; "WF H" lines, printed last by the chord):
	// the SSID and the IE Symbian asked for, the "wpaie" iovar result, the RSN/WPA IE the firmware really put
	// in the association request ("assoc_req_ies", read after the first EAPOL TX), and the first message 1
	// (EAPOL RX with ACK, no MIC) and the first EAPOL TX after it (message 2), as Ethernet frames
	TUint8 iConnSsid[32], iConnSsidLen;
	TUint8 iConnIe[64], iConnIeCopied;
	TInt32 iWpaIeErr, iAssocIeErr;
	TUint8 iAssocIe[64], iAssocIeLen, iAssocPending;
	TUint8 iEapolM1[160], iEapolM2[160];
	TUint16 iEapolM1Len, iEapolM2Len;
	// link quality while connected: WLC_E_TXFAIL events (kept out of iEvLog, they flooded it), and the RSSI
	// (dBm) the engine's GetLastRcpi reads: last, lowest, highest, number of reads
	TUint32 iTxFail, iRssiReads;
	TInt32 iRssiLast, iRssiMin, iRssiMax;
	};
const TInt KWlanScanLog = 8;
IMPORT_C STotoroWlanStats* TotoroWlanStats();
// wlanldd.ldd's DFC queue, created once and kept here: the WLAN engine frees and reloads the LDD on every
// WLAN use, and a second Kern::DfcQCreate of the same thread name failed the reload (handset 2026-11-22)
IMPORT_C TInt TotoroWlanDfcQ(TDfcQue*& aQue);
// virtual interrupt lines (EIntModem0.. EIntPointer): aMode 0 low, 1 high (level), 2 pulse
IMPORT_C void TotoroVirtualIrq(TInt aId, TInt aMode);
}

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

// qembian's exyin reads syborg-pointer registers at KHwBaseKmiPointer: on totoro that
// device is a FIFO in the variant (totoro_pointer.cpp), fed by EINPUT.
extern "C" {
IMPORT_C TUint32 TotoroPointerRead(TUint aReg);
IMPORT_C void TotoroPointerWrite(TUint aReg, TUint32 aValue);
IMPORT_C void TotoroPointerPush(TInt aX, TInt aY, TUint aFlags);	// 0..0x7FFF, DOWN 1 UP 2 MOVE 4
// WSERV's screen updates, synchronously: LCD.DLL registers its "push this area now" function, qembian's
// d_display calls TotoroFbUpdate from ctl 8/9 (in WSERV's thread, after drawing, before the next drawing).
// Box in portrait screen coordinates, x1/y1 exclusive. False: no driver registered.
typedef void (*TTotoroFbUpdateFn)(TInt aX0, TInt aY0, TInt aX1, TInt aY1);
IMPORT_C void TotoroFbRegister(TTotoroFbUpdateFn aFn);
IMPORT_C TBool TotoroFbUpdate(TInt aX0, TInt aY0, TInt aX1, TInt aY1);
// BMA222 accelerometer (totoro_accel.cpp): mg on the phone's axes (+x right, +y top, +z out of the screen,
// the reaction to gravity: face up reads +1000 z); KErrNone / KErrNotReady / KErrNotFound
IMPORT_C TInt TotoroAccelRead(TInt& aX, TInt& aY, TInt& aZ);
// qembian's syborg-sensor registers (ID, X, Y, Z, SEQ) served from the BMA222
IMPORT_C TUint32 TotoroSensorRead(TUint aReg);
}

static inline TUint32 ReadReg(TUint32 base, TUint aReg)
{
  if (base == KHwBaseKmiPointer)
    return TotoroPointerRead(aReg);
  if (base == KHwBaseSensor)
    return TotoroSensorRead(aReg);
  return *(volatile TUint32 *)(base + (aReg << 2));
}

static inline void WriteReg(TUint32 base, TUint aReg, TUint32 aVal)
{
  if (base == KHwBaseKmiPointer)
    {
    TotoroPointerWrite(aReg, aVal);
    return;
    }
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
	EVarCrumbFrames,			// 40: frames pushed to the panel (LCD.DLL)
	EVarCrumbCfgLen = 51,		// board config length seen by Init3 | first byte << 16
	EVarCrumbCfgHead = 52		// first 4 board config bytes seen by Init3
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

// Board config window (written by the boot stub; read by BoardConfig()).
static inline TInt BoardConfigCopy(char* aBuf, TInt aMax)
{
	const volatile TUint8* p = (const volatile TUint8*)(KHwSVPPlatformDevice + 0x400);
	TInt i = 0;
	for (; i < aMax - 1 && p[i]; i++)
		aBuf[i] = (char)p[i];
	aBuf[i] = 0;
	return i;
}

// An integer from the board config ("key=123;"), or aDefault.
static inline TInt BoardConfigIntValue(const char* aKey, TInt aDefault)
{
	const volatile TUint8* p = (const volatile TUint8*)(KHwSVPPlatformDevice + 0x400);
	TInt klen = 0;
	while (aKey[klen])
		++klen;
	for (TInt i = 0; i < 0x400 && p[i]; )
	{
		TInt k = 0;
		while (k < klen && i + k < 0x400 && p[i + k] == (TUint8)aKey[k])
			++k;
		if (k == klen && i + k < 0x400 && p[i + k] == '=')
		{
			TInt v = 0;
			for (i += k + 1; i < 0x400 && p[i] >= '0' && p[i] <= '9'; ++i)
				v = v * 10 + (p[i] - '0');
			return v;
		}
		while (i < 0x400 && p[i] && p[i] != ';')
			++i;
		if (i < 0x400 && p[i] == ';')
			++i;
	}
	return aDefault;
}

#endif  // __SYBORG_H__
