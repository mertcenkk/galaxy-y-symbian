// SPDX-License-Identifier: MIT
// totoro_evtrace.cpp: a small kernel event recorder (board config ev.enable, default on).
//
// A DKernelEventHandler (the variant is built with __DEBUGGER_SUPPORT__) records kernel events whose names
// match the current focus, and the reboot chord prints them as "EV R" lines (TotoroEvReport, called by
// TotoroWifiReport). Two focuses:
//
// ev.wlan=1 (the WLAN bring-up, 2026-11-20): S60 never loaded wlanldd.ldd / wlanpdd.pdd, and nothing said
//   whether the WLAN engine started. Names with "wlan", "wlm", "hotspot", "eap"; every LDD/PDD load.
//
// ev.wlan=0, default (installs, 2026-11-22): opening a .sis/.sisx/.jar/theme from File manager says
//   "File type is not supported" and Application manager's Installation files lists none of them,
//   while other file types open. All of them are SWInstSvrUI's data types (SWInstSvrUI_reg.rsc), found by
//   the recognizers recsisx.dll / recjar.dll / midp2iferecognizer.dll in ApsExe. Recorded: the installer,
//   recognizer and document-handler code segments (names in KInstallNames) at any time; after ev.late_s
//   seconds (default 45, the home screen is up) also every explicit DLL load (ECom plugins), every new
//   process, and every code segment mapped into an installer-path process.
//
// Kinds:
//   C  a matching code segment mapped into a process ("process:segment")
//   D  a matching DLL loaded explicitly (RLibrary::Load, e.g. an ECom plugin)
//   N  a process created after the late mark (fully constructed)
//   L/P  an LDD / PDD load (WLAN focus only)
//   X  a thread exit: every exit in a matching process, and abnormal exits everywhere
// Two lists: the first KEvFirst matching explicit loads and exits ("EV F", kept: e.g. which recognizers
// ApsExe loaded at boot) and a ring of the newest KEvMax events of any kind ("EV R").

#include <kernel/kern_priv.h>
#include "syborg_priv.h"

const TInt KEvMax = 40;			// ring, newest kept (the reboot chord's lines share the 8 KB log ring)
const TInt KEvFirst = 16;		// first matching events, never overwritten
const TInt KEvName = 52;

static TBool EvWlanFocus;
static TUint32 EvLateMs;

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
static SEv EvFirstList[KEvFirst];
static volatile TUint32 EvFirstPos;
static TUint32 EvOther;
static DKernelEventHandler* EvHandler;

static TUint32 EvMs()
	{
	return (TUint32)((TUint64)NKern::TickCount() * (TUint64)NKern::TickPeriod() / 1000);
	}

static TBool EvLate()
	{
	return EvMs() >= EvLateMs;
	}

static const char* const KWlanNames[] = { "wlan", "wlm", "hotspot", "eap", 0 };
// the install path: installer server/UI and its plugins, SIS helpers and registry, the recognizers for
// its data types, the Java installer, Application manager, the document handler File manager opens with
static const char* const KInstallNames[] = { "swinst", "sisx", "sishelper", "sisregistry", "swis", "recjar",
	"midp2ife", "midp2install", "midletinst", "javainst", "appmngr", "documenthandler", "apsexe", 0 };
// processes whose every code segment is recorded after the late mark
static const char* const KInstallProcs[] = { "swinst", "apsexe", "appmngr", "javainst", "midp2", 0 };

// case-insensitive substring match against a 0-terminated list
static TBool EvMatch(const TDesC8& aName, const char* const* aList)
	{
	TBuf8<KEvName> n;
	n.Copy(aName.Left(KEvName));
	for (TInt i = 0; i < n.Length(); i++)
		if (n[i] >= 'A' && n[i] <= 'Z')
			n[i] = (TUint8)(n[i] + 0x20);
	for (; *aList; ++aList)
		if (n.Find(TPtrC8((const TUint8*)*aList)) >= 0)
			return ETrue;
	return EFalse;
	}

static TBool EvNameOfInterest(const TDesC8& aName)
	{
	return EvMatch(aName, EvWlanFocus ? KWlanNames : KInstallNames);
	}

// WLAN focus: its own processes; install focus: the installer-path processes
static TBool EvProcOfInterest(const TDesC8& aName)
	{
	return EvMatch(aName, EvWlanFocus ? KWlanNames : KInstallProcs);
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

static void EvClear(SEv& e, TUint8 aKind)
	{
	e.iMs = EvMs();
	e.iKind = aKind;
	e.iExitType = 0;
	e.iReason = 0;
	e.iName.Zero();
	e.iCat.Zero();
	}

static SEv& EvNew(TUint8 aKind)
	{
	TUint32 i = __e32_atomic_add_ord32(&EvPos, 1);
	SEv& e = EvRing[i % KEvMax];
	EvClear(e, aKind);
	return e;
	}

// a matching event is also copied into the first-events list while it has room
static void EvKeepFirst(const SEv& aEv)
	{
	if (EvFirstPos >= (TUint32)KEvFirst)
		return;
	TUint32 i = __e32_atomic_add_ord32(&EvFirstPos, 1);
	if (i < (TUint32)KEvFirst)
		EvFirstList[i] = aEv;
	}

static void EvCodeSeg(TUint8 aKind, DCodeSeg* aSeg, DProcess* aProc, TBool aAll)
	{
	if (!aSeg)
		return;
	const TBool named = EvNameOfInterest(aSeg->iRootName);
	if (!aAll && !named)
		{
		// install focus, after the late mark: every explicit load, and every segment of an installer process
		if (EvWlanFocus || !EvLate())
			return;
		if (EvMatch(aSeg->iRootName, KWlanNames))	// wsfserver reloads its EAP plugins at every WLAN scan
			return;
		TBuf8<KEvName> proc;
		EvAppendObj(proc, aProc);
		if (aKind != 'D' && !EvProcOfInterest(proc))
			return;
		}
	SEv& e = EvNew(aKind);
	EvAppendObj(e.iName, aProc);
	if (aProc && e.iName.Length() < e.iName.MaxLength())
		e.iName.Append(':');
	e.iName.Append(aSeg->iRootName.Left(e.iName.MaxLength() - e.iName.Length()));
	if (named && aKind == 'D')	// explicit loads only: client DLLs (SWInstCli, sisregistryclient) map into many processes
		EvKeepFirst(e);
	}

static void EvProcess(DProcess* aProc)
	{
	if (!aProc || EvWlanFocus || !EvLate())
		return;
	SEv& e = EvNew('N');
	EvAppendObj(e.iName, aProc);
	}

static void EvKill(DThread* aThread)
	{
	if (!aThread)
		return;
	TBuf8<KEvName> name;
	EvAppendObj(name, aThread->iOwningProcess);
	const TBool ours = EvProcOfInterest(name);
	const TBool abnormal = aThread->iExitType != EExitKill || aThread->iExitReason != KErrNone;
	if (!ours)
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
	const TBool wlan = EvProcOfInterest(name);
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
		if (EvWlanFocus)
			EvCodeSeg('L', (DCodeSeg*)a1, NULL, ETrue);
		break;
	case EEventLoadPdd:
		if (EvWlanFocus)
			EvCodeSeg('P', (DCodeSeg*)a1, NULL, ETrue);
		break;
	case EEventLoadedProcess:
		EvProcess((DProcess*)a1);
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
	EvWlanFocus = BoardConfigIntValue("ev.wlan", 0) != 0;
	EvLateMs = (TUint32)BoardConfigIntValue("ev.late_s", 45) * 1000;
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
	const TUint32 nf = EvFirstPos < (TUint32)KEvFirst ? EvFirstPos : (TUint32)KEvFirst;
	Kern::Printf("EV R: focus %s, late mark %d s; %d events (%d shown), first matches %d (%d shown), abnormal exits elsewhere %d",
				 EvWlanFocus ? "wlan" : "install", EvLateMs / 1000, pos, n, EvFirstPos, nf, EvOther);
	for (TUint32 i = 0; i < nf + n; ++i)
		{
		const TBool first = i < nf;
		const SEv& e = first ? EvFirstList[i] : EvRing[(pos - n + (i - nf)) % KEvMax];
		const char* tag = first ? "EV F" : "EV R";
		char name[KEvName + 1], cat[17];
		EvCStr(name, e.iName);
		EvCStr(cat, e.iCat);
		if (e.iKind == 'X')
			Kern::Printf("%s: %6d X %s exit %d %d %s", tag, e.iMs, name, e.iExitType, e.iReason, cat);
		else
			Kern::Printf("%s: %6d %c %s", tag, e.iMs, e.iKind, name);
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
