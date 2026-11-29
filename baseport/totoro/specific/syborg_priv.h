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
* Description:
*
*/

#ifndef __SYBORG_PRIV_H__
#define __SYBORG_PRIV_H__

#include <e32const.h>
#include <arm.h>
#include <assp.h>
#include <syborg.h>

#define	_LOCK		TInt irq=NKern::DisableAllInterrupts();
#define	_UNLOCK		NKern::RestoreInterrupts(irq);

const TUint32 K1000HzTickMatchLoad = 32;	// totoro: GPT 32768 Hz / 32 = 1024 Hz (KMsTickPeriod 977 us)
const TInt KNumHwInts = 96;			// totoro: BCM21553 INTC, 3 banks of 32
const TInt KFirstVirtualInt = 160;	// after the GPIO range 96..159 (not yet)
const TInt KNumVirtualInts = 4;		// EIntModem0/1, EIntFb, EIntPointer
const TInt KNumSyborgInts = KFirstVirtualInt + KNumVirtualInts;

TInt TotoroModemInit();
void TotoroAccelInit();		// totoro_accel.cpp: BMA222 test log (accel.trace)
void TotoroBacklightInit();	// totoro_backlight.cpp: AAT1401 GPIO 17 backlight (bl.enable)
TInt TotoroRtcRead(TInt& aSecFrom2000);	// totoro_pmu.cpp: MAX8986 RTC (I2C1 0x68)
TInt TotoroRtcWrite(TInt aSecFrom2000);
void TotoroVibraInit();		// totoro_pmu.cpp: MAX8986 AUXLDO1 vibrator (vibra.enable)
void TotoroVibraSet(TBool aOn, TInt aMaxMs);
void TotoroBattInit();		// totoro_pmu.cpp: BCM AUXADC ch3 + MAX8986 ENV1 (batt.enable)
void TotoroBtInit();		// totoro_bt.cpp: BCM4330 Bluetooth bring-up + UART-B HCI transport (bt.enable)
void TotoroWifiInit();		// totoro_wifi.cpp: BCM4330 Wi-Fi phase 1 SDIO1 probe (wifi.enable)
TBool TotoroWifiStagedMac(TUint8 aMac[6]);	// totoro_wifi.cpp: WLANMAC.TXT from the boot stub, normal order
TBool TotoroPmuSimLdo(TInt aVolt);	// totoro_pmu.cpp: SIM supply, modem PMU_SIMVolt_t (0 3.0 V, 1 2.5 V, 2 off, 3 1.8 V)
TBool TotoroPmuSimLdoOn();
void TotoroPmuSimReport(TInt& aOpMod, TInt& aLdoCtrl, TInt& aLastVolt, TInt& aLastOk);
void TotoroCpInit();		// totoro_cp.cpp: read-only probe of the modem CPU and its IPC shared memory (cp.probe)
void TotoroCpReport();
void TotoroModemReportDeliveries();	// totoro_modem.cpp: "MD L" lines, the last 16 messages the fake modem delivered
void TotoroModemSnapshotDeliveries(TUint32 aMs);	// totoro_modem.cpp: freeze a copy at a TSY (c32exe) death
void TotoroModemReportHistogram();	// totoro_modem.cpp: "MD H" requests since boot by kind, busiest first
// totoro_cp.cpp: the real network for the fake modem (ISI NET_REG_STATUS, 3GPP BCD PLMN, LAC, CI, RSSI %, -dBm);
// EFalse until the radio is on
TBool TotoroCpNetState(TUint8& aReg, TUint8* aPlmn, TUint16& aLac, TUint32& aCi, TUint8& aPct, TUint8& aDbm,
					   char* aName, TUint8& aNameLen);	// aName: 16 characters		// totoro_cp.cpp: "CP R" lines on the reboot chord
void TotoroCpUssdSend(TUint8 aDcs, TUint8 aType, const TUint8* aData, TInt aLen);
TBool TotoroCpUssdTake(TUint8& aDcs, TUint8& aType, TUint8* aData, TUint8& aLen);
void TotoroModemReportRequests();	// totoro_modem.cpp: "MD R" lines, the last requests to the fake modem
void TotoroEvTraceInit();	// totoro_evtrace.cpp: kernel event recorder (ev.enable, default 1; ev.wlan=1 WLAN focus, else installs)
void TotoroEvReport();		// totoro_evtrace.cpp: "EV R" lines
void TotoroModemSetBattery(TUint8 aBars, TUint8 aChg, TBool aSendInd);
void TotoroModemSetHeadset(TBool aIn);	// totoro_modem.cpp: 3.5 mm headset -> PN_ACCESSORY 1C 37 indications (S60 accessories)
void TotoroAudioInit();		// totoro_audio.cpp: native AUDVOC syborg-snd backend + audio.test=1
void TotoroAudioTick();		// totoro_audio.cpp: 1 ms GPT1 ISR feeder for AUDVOC PR FIFO
void TotoroAudioReport();		// totoro_audio.cpp: "AU R" lines, the last stream starts (reboot chord)
void TotoroBacklightReport();	// totoro_backlight.cpp: "BL R" lines, the last backlight events (reboot chord)
TBool TotoroSndRingWritten(TInt aSlot, TUint32 aPos, TUint64* aTarget);
TUint32 TotoroSndPending(TInt aSlot, TUint64 aTarget);
TUint32 TotoroSndRingSize(TInt aSlot);
void TotoroSndBeep(TUint32 aHz, TUint32 aMs, TUint32 aGain);

class SyborgInterrupt : public Interrupt
{
public:
	static void IrqDispatch();
	static void FiqDispatch();
	static void DisableAndClearAll();
	static void Init1();
	static void Init3();
	static void Spurious(TAny* anId);
	static void MsTimerTick(TAny* aPtr);
	static void KickWatchdog();
	static void PerfInit();
	static void PerfReport();
	static void PerfSample();
	static TUint32 TickCount;
	static TUint32 RunTicks;		// watchdog kicks stop here (board config totoro.run_s)
	// virtual interrupts (KFirstVirtualInt + n): level and enable, bit n
	static void SetVirtual(TInt aId, TBool aLevel);
	static volatile TUint32 VirtLevel;
	static volatile TUint32 VirtEnabled;
	static volatile TUint32 VirtPulse;	// one dispatch each, then cleared (edge-like sources)

	static SInterruptHandler Handlers[KNumSyborgInts];
};

class Syborg : public Asic
{
public:
	IMPORT_C Syborg();

public:
	// Initialisation
	IMPORT_C virtual TMachineStartupType StartupReason();
	IMPORT_C virtual void Init1();
	IMPORT_C virtual void Init3();

	// Power management
	IMPORT_C virtual void Idle();

	IMPORT_C void DebugInit();
	IMPORT_C virtual void DebugOutput(TUint aChar);
	static void LogPutc(TUint aChar);		// totoro: scratch-RAM log ring

	// Timing
	IMPORT_C virtual TInt MsTickPeriod();
	IMPORT_C virtual TInt SystemTimeInSecondsFrom2000(TInt& aTime);
	IMPORT_C virtual TInt SetSystemTimeInSecondsFrom2000(TInt aTime);
	IMPORT_C virtual TUint32 NanoWaitCalibration();

	// HAL
	virtual TInt VariantHal(TInt aFunction, TAny* a1, TAny* a2);

	// Machine configuration
	virtual TPtr8 MachineConfiguration();

	TUint32 iDebugPortBase;

	static Syborg* Variant;
	static TPhysAddr VideoRamPhys;
	static TPhysAddr VideoRamPhysSecure;
	NTimerQ* iTimerQ;
};

GLREF_D Syborg TheVariant;

#endif  // __SYBORG_PRIV_H__

