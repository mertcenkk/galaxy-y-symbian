// totoro_evtrace.cpp: a small kernel event recorder for the WLAN start-up (board config ev.enable, default on).
//
// Why: on the handset S60 never loaded wlanldd.ldd / wlanpdd.pdd (WF R: "pdd loads 0"), and nothing says
// whether the WLAN engine (WlmServerExe, WlmServerSrv.dll) started, which WLAN DLLs it mapped, or how it
// ended. A DKernelEventHandler (the variant is built with __DEBUGGER_SUPPORT__) records, from boot:
//   C  a WLAN code segment (name has "wlan", "wlm" or "hotspot") mapped into a process
//   D  the same, loaded explicitly (RLibrary::Load, e.g. an ECom plugin)
//   L/P  every LDD / PDD load (the loader found the file and is about to call its factory)
//   X  a thread exit: every exit in a WLAN process, and the first KMaxOther abnormal exits elsewhere
// The reboot chord prints them as "EV R" lines (TotoroEvReport, called by TotoroWifiReport).

#include <kernel/kern_priv.h>
#include "syborg_priv.h"

const TInt KEvMax = 40;			// ring, newest kept (the reboot chord's lines share the 8 KB log ring)
const TInt KMaxOther = 16;		// abnormal exits outside the WLAN processes (the rest are only counted)
const TInt KEvName = 52;

struct SEv
	{
	TUint32 iMs;
	TUint8 iKind;		// 'C', 'L', 'P', 'X'
	TUint8 iExitType;	// X: TExitType
	TInt iReason;		// X: exit reason
	TBuf8<KEvName> iName;
	TBuf8<16> iCat;		// X: exit category
	};

static SEv EvRing[KEvMax];
static volatile TUint32 EvPos;
static TUint32 EvOther, EvOtherDropped;
static DKernelEventHandler* EvHandler;

static TUint32 EvMs()
	{
	return (TUint32)((TUint64)NKern::TickCount() * (TUint64)NKern::TickPeriod() / 1000);
	}

// case-insensitive: "wlan", "wlm", "hotspot", "eap"
static TBool EvWlanName(const TDesC8& aName)
	{
	TBuf8<KEvName> n;
	n.Copy(aName.Left(KEvName));
	for (TInt i = 0; i < n.Length(); i++)
		if (n[i] >= 'A' && n[i] <= 'Z')
			n[i] = (TUint8)(n[i] + 0x20);
	return n.Find(_L8("wlan")) >= 0 || n.Find(_L8("wlm")) >= 0 || n.Find(_L8("hotspot")) >= 0 ||
		   n.Find(_L8("eap")) >= 0;
	}

static void EvAppendObj(TDes8& aBuf, DObject* aObj)
	{
	if (!aObj)
		return;
	TBuf8<0x80> n;
	aObj->TraceAppendName(n, EFalse);
	TInt b = n.Locate('[');				// "WlmServerExe[101f8ec5]0001" -> "WlmServerExe"
	if (b >= 0)
		n.SetLength(b);
	aBuf.Append(n.Left(aBuf.MaxLength() - aBuf.Length()));
	}

static SEv& EvNew(TUint8 aKind)
	{
	TUint32 i = __e32_atomic_add_ord32(&EvPos, 1);
	SEv& e = EvRing[i % KEvMax];
	e.iMs = EvMs();
	e.iKind = aKind;
	e.iExitType = 0;
	e.iReason = 0;
	e.iName.Zero();
	e.iCat.Zero();
	return e;
	}

static void EvCodeSeg(TUint8 aKind, DCodeSeg* aSeg, DProcess* aProc, TBool aAll)
	{
	if (!aSeg)
		return;
	if (!aAll && !EvWlanName(aSeg->iRootName))
		return;
	SEv& e = EvNew(aKind);
	EvAppendObj(e.iName, aProc);
	if (aProc && e.iName.Length() < e.iName.MaxLength())
		e.iName.Append(':');
	e.iName.Append(aSeg->iRootName.Left(e.iName.MaxLength() - e.iName.Length()));
	}

static void EvKill(DThread* aThread)
	{
	if (!aThread)
		return;
	TBuf8<KEvName> name;
	EvAppendObj(name, aThread->iOwningProcess);
	const TBool wlan = EvWlanName(name);
	const TBool abnormal = aThread->iExitType != EExitKill || aThread->iExitReason != KErrNone;
	if (!wlan)
		{
		if (!abnormal)
			return;
		++EvOther;
		}
	SEv& e = EvNew('X');
	e.iName = name;
	if (e.iName.Length() + 2 <= e.iName.MaxLength())
		e.iName.Append(_L8("::"));
	EvAppendObj(e.iName, aThread);
	e.iExitType = aThread->iExitType;
	e.iReason = aThread->iExitReason;
	e.iCat.Copy(aThread->iExitCategory.Left(e.iCat.MaxLength()));
	if (ours)
		EvKeepFirst(e);
	// the TSY lives in c32exe: keep what the fake modem had just delivered to it (MD L), before later traffic to its
	// still-open channel overwrites the ring
	if (abnormal && name.Length() >= 6 && name.Left(6) == _L8("c32exe"))
		TotoroModemSnapshotDeliveries(e.iMs);
	}

// Hardware exceptions (KERN-EXEC 3 and friends): where, with the registers. WLAN processes first.
struct SExc
	{
	TUint32 iMs;
	TBuf8<KEvName> iName;
	TUint32 iCode, iPc, iFar, iFsr, iLr, iSp, iR[8], iCpsr;
	};
const TInt KExcMax = 6;
static SExc EvExc[KExcMax];
static volatile TUint32 EvExcCount;
static TInt EvExcOther;

static void EvHwExc(const TArmExcInfo* aInfo)
	{
	if (!aInfo)
		return;
	DThread* t = &Kern::CurrentThread();
	TBuf8<KEvName> name;
	EvAppendObj(name, t->iOwningProcess);
	const TBool wlan = EvWlanName(name);
	if (!wlan && EvExcOther >= 2 && EvMs() < 60000)	// keep early faults capped, always keep late faults
		return;
	const TUint32 i = __e32_atomic_add_ord32(&EvExcCount, 1);
	if (i >= (TUint32)KExcMax)
		return;
	if (!wlan)
		++EvExcOther;
	SExc& e = EvExc[i];
	e.iMs = EvMs();
	e.iName = name;
	if (e.iName.Length() + 2 <= e.iName.MaxLength())
		e.iName.Append(_L8("::"));
	EvAppendObj(e.iName, t);
	e.iCode = aInfo->iExcCode;
	e.iPc = aInfo->iR15;
	e.iFar = aInfo->iFaultAddress;
	e.iFsr = aInfo->iFaultStatus;
	e.iLr = aInfo->iR14;
	e.iSp = aInfo->iR13;
	e.iCpsr = aInfo->iCpsr;
	e.iR[0] = aInfo->iR0; e.iR[1] = aInfo->iR1; e.iR[2] = aInfo->iR2; e.iR[3] = aInfo->iR3;
	e.iR[4] = aInfo->iR4; e.iR[5] = aInfo->iR5; e.iR[6] = aInfo->iR6; e.iR[7] = aInfo->iR7;
	}

static TUint EvCallback(TKernelEvent aEvent, TAny* a1, TAny* a2, TAny*)
	{
	switch (aEvent)
		{
	case EEventHwExc:
		EvHwExc((const TArmExcInfo*)a1);
		break;
	case EEventAddCodeSeg:
		EvCodeSeg('C', (DCodeSeg*)a1, (DProcess*)a2, EFalse);
		break;
	case EEventAddLibrary:
		{
		DLibrary* lib = (DLibrary*)a1;
		DThread* t = (DThread*)a2;
		if (lib)
			EvCodeSeg('D', lib->iCodeSeg, t ? t->iOwningProcess : NULL, EFalse);
		break;
		}
	case EEventLoadLdd:
		EvCodeSeg('L', (DCodeSeg*)a1, NULL, ETrue);
		break;
	case EEventLoadPdd:
		EvCodeSeg('P', (DCodeSeg*)a1, NULL, ETrue);
		break;
	case EEventKillThread:
		EvKill((DThread*)a1);
		break;
	default:
		break;
		}
	return DKernelEventHandler::ERunNext;
	}

static void EvStart(TAny*)
	{
	NKern::ThreadEnterCS();
	EvHandler = new DKernelEventHandler(EvCallback, NULL);
	TInt r = EvHandler ? EvHandler->Add() : KErrNoMemory;
	NKern::ThreadLeaveCS();
	Kern::Printf("totoro EV: kernel event recorder %s (%d)", r == KErrNone ? "on" : "failed", r);
	}

static TDfc* EvStartDfc;

void TotoroEvTraceInit()
	{
	if (!BoardConfigIntValue("ev.enable", 1))
		return;
	EvStartDfc = new TDfc(EvStart, NULL, Kern::DfcQue0(), 0);	// thread context, before the user side starts
	if (EvStartDfc)
		EvStartDfc->Enque();
	}

static void EvCStr(char* aOut, const TDesC8& aIn)	// aOut holds aIn.Length() + 1
	{
	TInt i = 0;
	for (; i < aIn.Length(); i++)
		aOut[i] = (char)aIn[i];
	aOut[i] = 0;
	}

void TotoroEvReport()
	{
	if (!EvHandler)
		{
		Kern::Printf("EV R: recorder off (ev.enable=0 or not started)");
		return;
		}
	const TUint32 pos = EvPos;
	const TUint32 n = pos < (TUint32)KEvMax ? pos : (TUint32)KEvMax;
	Kern::Printf("EV R: %d events (%d shown), other abnormal exits %d (+%d not kept)", pos, n, EvOther, EvOtherDropped);
	for (TUint32 i = pos - n; i != pos; ++i)
		{
		const SEv& e = EvRing[i % KEvMax];
		char name[KEvName + 1], cat[17];
		EvCStr(name, e.iName);
		EvCStr(cat, e.iCat);
		if (e.iKind == 'X')
			Kern::Printf("EV R: %6d X %s exit %d %d %s", e.iMs, name, e.iExitType, e.iReason, cat);
		else
			Kern::Printf("EV R: %6d %c %s", e.iMs, e.iKind, name);
		}
	const TInt ne = EvExcCount < (TUint32)KExcMax ? (TInt)EvExcCount : KExcMax;
	for (TInt i = 0; i < ne; i++)
		{
		const SExc& x = EvExc[i];
		char name[KEvName + 1];
		EvCStr(name, x.iName);
		Kern::Printf("EV E: %6d %s code %d pc %08x far %08x fsr %03x lr %08x sp %08x cpsr %08x", x.iMs, name, x.iCode,
					 x.iPc, x.iFar, x.iFsr, x.iLr, x.iSp, x.iCpsr);
		Kern::Printf("EV E:   r0-r7 %08x %08x %08x %08x %08x %08x %08x %08x", x.iR[0], x.iR[1], x.iR[2], x.iR[3],
					 x.iR[4], x.iR[5], x.iR[6], x.iR[7]);
		}
	}
