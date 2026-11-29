// totoro (Samsung GT-S5360, symbian-s5360): the host of qembian's fake modem
// inside the variant. The modem itself is qembian's core
// (src/qemu-syborg/hw/arm/syborg_modem_core.c: ISI protocol, reply table, SIM,
// SMS, power), shared with its QEMU device and its hosted EKA2 board
// (src/hosted/variant/hmodem.cpp, the model for this file). This file gives it:
//  - the two register windows (port 0 and 1, 0x2000 each), reached by the ISC
//    stand-ins through TotoroModemRead/Write (iscpeer.inl, __TOTORO__);
//  - interrupts: virtual lines EIntModem0/1 (SyborgInterrupt::SetVirtual);
//  - timers: NTimer one-shots; power: a reset into recovery (no power-off yet);
//  - its own stack: the core keeps 2 KB frames on the stack, more than a
//    thread's supervisor stack can spare. Every call runs with interrupts off
//    (unicore: that is the lock), so one static stack is enough.
// The reply table is generated at build time from the device profile
// (tools/totoro/gen_modem.py -> modem_replies.inc).

#include <syborg_priv.h>

extern "C" {
#define SYBMODEM_HOSTED
#include "syborg_modem_core.h"
}

#include "modem_replies.inc"	// static const char KModemReplies[] (may be "")

struct SybModemTimer
	{
	SybModemTimer(void (*aFn)(void*), void* aArg)
		: iTimer(&Expired, this), iFn(aFn), iArg(aArg) {}
	static void Expired(TAny* aPtr);
	NTimer iTimer;
	void (*iFn)(void*);
	void* iArg;
	};

static SyborgModemState* Modem;
static TBool ModemReady;
static char ModemConfig[0x400];
static TBool InModem;

const TInt KModemStackWords = 0x5000 / 8;		// 20 KB
static TUint64 ModemStack[KModemStackWords];

// guest errors are kept and printed after the call (interrupts are off inside)
static char PendingError[160];
static TInt PendingPower;
static TDfc* PowerDfc;

// run aFn(aArg) on the modem stack: r0 = fn, r1 = arg, r2 = stack top
extern "C" __attribute__((naked, noinline)) void TotoroCallOnStack(void (*)(void*), void*, void*)
	{
	asm volatile(
		"stmfd	sp!, {r4, lr}	\n"
		"mov	r4, sp			\n"
		"mov	sp, r2			\n"
		"mov	r2, r0			\n"
		"mov	r0, r1			\n"
		"blx	r2				\n"
		"mov	sp, r4			\n"
		"ldmfd	sp!, {r4, pc}	\n");
	}

enum TOp { EOpRead, EOpWrite, EOpCall };
struct SOp
	{
	TOp iOp;
	TUint iPort;
	TUint32 iOff;
	TUint32 iValue;
	void (*iFn)(void*);
	void* iArg;
	};

static void OpFn(void* aOp)
	{
	SOp& o = *(SOp*)aOp;
	switch (o.iOp)
		{
	case EOpRead:
		o.iValue = sybmodem_read(Modem, o.iPort, o.iOff, 4);
		break;
	case EOpWrite:
		sybmodem_write(Modem, o.iPort, o.iOff, o.iValue, 4);
		break;
	case EOpCall:
		o.iFn(o.iArg);
		break;
		}
	}

static void Run(SOp& aOp)
	{
	TInt irq = NKern::DisableAllInterrupts();
	if (Modem)
		Modem->now_ms = (uint32_t)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);	// delivery log stamps
	if (InModem)
		OpFn(&aOp);			// cannot happen (nothing re-enters the core); never share the stack
	else
		{
		InModem = ETrue;
		TotoroCallOnStack(&OpFn, &aOp, ModemStack + KModemStackWords);
		InModem = EFalse;
		}
	NKern::RestoreInterrupts(irq);
	if (PendingError[0])
		{
		Kern::Printf("totoro modem: %s", PendingError);
		PendingError[0] = 0;
		}
	}

void SybModemTimer::Expired(TAny* aPtr)		// timer IDFC
	{
	SybModemTimer* t = (SybModemTimer*)aPtr;
	SOp o = { EOpCall, 0, 0, 0, t->iFn, t->iArg };
	Run(o);
	}

// ---- what the core needs from its host

extern "C" void* totoro_modem_alloc_zero(size_t aSize)
	{
	return Kern::AllocZ(aSize);			// set-up only (the reply table)
	}

static void HostSetIrq(void*, int aPort, int aLevel)
	{
	SyborgInterrupt::SetVirtual(aPort ? EIntModem1 : EIntModem0, aLevel != 0);
	}

static void HostTimerMod(void*, SybModemTimer* aT, int aMs)
	{
	TInt ticks = NKern::TimerTicks(aMs > 0 ? aMs : 1);
	aT->iTimer.Cancel();
	aT->iTimer.OneShot(ticks > 0 ? ticks : 1);
	}

static void HostTimerDel(void*, SybModemTimer* aT)
	{
	aT->iTimer.Cancel();
	}

static void HostGuestError(void*, const char* aText)
	{
	TInt i = 0;
	for (; aText[i] && aText[i] != '\n' && i < (TInt)sizeof(PendingError) - 1; ++i)
		PendingError[i] = aText[i];
	PendingError[i] = 0;
	}

static void HostPower(void*, int aWhat)
	{
	PendingPower = aWhat;
	if (PowerDfc)
		{
		if (!PowerDfc->iDfcQ)
			PowerDfc->SetDfcQ(Kern::DfcQue0());
		PowerDfc->Add();
		}
	}

static void PowerDfcFn(TAny*)
	{
	Kern::Printf("totoro modem: the modem %s the phone (-> reset into recovery)",
				 PendingPower == 1 ? "switches off" : "resets");
	// the same report as the reboot chord, so a reset S60 asks for (a system-critical app died: run14, the phone app)
	// keeps the evidence: requests by kind (MD H), the TSY's last messages (MD L), the CP state
	TotoroWifiReport();
	Kern::Restart(0);
	}

static bool HostNetPresent(void*) { return false; }
static void HostNetSend(void*, const uint8_t*, size_t) {}
static void HostNetFlush(void*) {}
static bool HostSndRingWritten(void*, int aSlot, uint32_t aPos, uint64_t* aTarget)
	{
	TUint64 t = 0;
	TBool ok = TotoroSndRingWritten(aSlot, aPos, &t);
	if (ok && aTarget)
		*aTarget = t;
	return ok != EFalse;
	}
static uint32_t HostSndPending(void*, int aSlot, uint64_t aTarget) { return TotoroSndPending(aSlot, aTarget); }
static uint32_t HostSndRingSize(void*, int aSlot) { return TotoroSndRingSize(aSlot); }
static void HostSndBeep(void*, uint32_t aHz, uint32_t aMs, uint32_t aGain) { TotoroSndBeep(aHz, aMs, aGain); }

// the real modem CPU's network (totoro_cp.cpp), for PN_NETWORK registration and RSSI (zz-modem-live-net.patch)
static TBool LiveNetOn;						// cp.live (default 1)

static bool HostLiveNet(void*, SybModemLiveNet* aNet)
	{
	TUint8 reg, pct, dbm;
	TUint16 lac;
	TUint32 ci;
	TUint8 nameLen;
	if (!LiveNetOn || !TotoroCpNetState(reg, aNet->plmn, lac, ci, pct, dbm, aNet->name, nameLen))
		return false;
	aNet->name_len = nameLen;
	aNet->reg = reg;
	aNet->lac = lac;
	aNet->ci = ci;
	aNet->rssi_pct = pct;
	aNet->rssi_dbm = dbm;
	return true;
	}

static void HostUssdSend(void*, uint8_t aDcs, uint8_t aType, const uint8_t* aData, int aLen)
	{
	if (LiveNetOn)
		TotoroCpUssdSend(aDcs, aType, aData, aLen);
	}

static bool HostUssdTake(void*, uint8_t* aDcs, uint8_t* aType, uint8_t* aData, uint8_t* aLen)
	{
	TUint8 dcs = 0, type = 0, len = 0;
	if (!LiveNetOn || !TotoroCpUssdTake(dcs, type, aData, len))
		return false;
	*aDcs = dcs;
	*aType = type;
	*aLen = len;
	return true;
	}

static const SybModemHost ModemHost =
	{
	HostSetIrq, HostTimerMod, HostTimerDel, HostGuestError, HostPower,
	HostNetPresent, HostNetSend, HostNetFlush,
	HostSndRingWritten, HostSndPending, HostSndRingSize, HostSndBeep
	};

// ---- the register windows, for the ISC stand-ins

static TBool Decode(TUint32 aAddr, TUint& aPort, TUint32& aOff)
	{
	TUint32 o = aAddr - KHwBaseModem;
	aPort = o / MODEM_WINDOW;
	aOff = o % MODEM_WINDOW;
	return ModemReady && aPort < MODEM_PORTS && !(aOff & 3);
	}

EXPORT_C TUint32 TotoroModemRead(TUint32 aAddr)
	{
	SOp o = { EOpRead, 0, 0, 0, NULL, NULL };
	if (!Decode(aAddr, o.iPort, o.iOff))
		return 0;
	Run(o);
	return o.iValue;
	}

// Shadow first 64 bytes of each port's TX buffer to sniff PN_ACCESSORY 0x1C 0x67 (vibra) and record the audio
// requests ("MD A")
const TInt KTxShadowWords = 16;
static TUint32 TxShadow[2][KTxShadowWords];
static TUint32 TxShadowLen[2];
static TUint32 TxShadowChannel[2];		// register 0x04: the ISC channel (the frame's own objects are 00 00)

// The last requests the phone sent to the fake modem (resource << 8 | message id, newest last), printed on the
// reboot chord: an unanswered request (e.g. wlanhwinit's MAC / calibration read) shows up here even after its
// "no reply" log line has left the 8 KB ring.
const TInt KModemReqLog = 32;
static TUint16 ModemReqLog[KModemReqLog];
static TUint32 ModemReqPos;

// The first distinct requests since boot, never overwritten ("MD F"): the start-up queries (feature info,
// product profile, wlanhwinit) are long gone from the ring above by the time the reboot chord runs.
const TInt KModemFirstLog = 48;
static TUint16 ModemFirstLog[KModemFirstLog];
static TInt ModemFirstCount;

extern "C" uint32_t sybmodem_pp_reads, sybmodem_pp_entries[8];	// modem core (qembian-patches/modem-pp-wlan.patch)
extern "C" uint8_t sybmodem_pp_raw[4][24];						// first 4 PP read requests: len, bytes [8..30]

// Audio requests with their bytes ("MD A" on the reboot chord): the audio manager (0x0B), PN_AUDIO_ROUTE (0x77)
// and the DSP (0xF3, without the F3 0x34 ring pacing, ~100 a second), the last KAudReqLog, newest last. For
// comparing what the audio server asks for a native stream and a Java one.
const TInt KAudReqLog = 64;
const TInt KAudReqBytes = 8 + 24;			// header + the first 24 bytes from [8] (the 8 KB log ring must hold them all)
struct SAudReq { TUint32 iMs; TUint16 iLen; TUint8 iPort; TUint8 iRepeat; TUint8 iData[KAudReqBytes]; };
static SAudReq AudReqLog[KAudReqLog];
static TUint32 AudReqPos;

static void LogAudioRequest(TUint aPort, const TUint8* b)
	{
	if (b[3] != 0x0B && b[3] != 0x77 && !(b[3] == 0xF3 && b[9] != 0x34))
		return;
	const TUint16 len = (TUint16)TxShadowLen[aPort];
	if (AudReqPos)
		{
		SAudReq& last = AudReqLog[(AudReqPos - 1) % KAudReqLog];		// identical repeats collapse
		if (last.iLen == len && last.iPort == aPort && memcompare(last.iData + 9, KAudReqBytes - 9, b + 9, KAudReqBytes - 9) == 0)
			{
			if (last.iRepeat < 255)
				++last.iRepeat;
			return;
			}
		}
	SAudReq& r = AudReqLog[AudReqPos++ % KAudReqLog];
	r.iMs = (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	r.iLen = len;
	r.iPort = (TUint8)aPort;
	r.iRepeat = 0;
	memcpy(r.iData, b, sizeof(r.iData));
	}

static void ReportAudioRequests()
	{
	const TUint32 n = AudReqPos < (TUint32)KAudReqLog ? AudReqPos : (TUint32)KAudReqLog;
	Kern::Printf("MD A: %d audio requests since boot (0B, 77, F3 but 34; repeats collapsed), last %d: ms res len xN: [9..]",
				 AudReqPos, n);
	for (TUint32 i = AudReqPos - n; i < AudReqPos; i++)
		{
		const SAudReq& r = AudReqLog[i % KAudReqLog];
		const TUint8* d = r.iData;
		TInt len = r.iLen < KAudReqBytes ? r.iLen : KAudReqBytes;
		char hex[2 * KAudReqBytes + 1];
		TInt h = 0;
		for (TInt k = 9; k < len; k++)		// from the message id; the transaction id is left out
			{
			static const char KHex[] = "0123456789abcdef";
			hex[h++] = KHex[d[k] >> 4];
			hex[h++] = KHex[d[k] & 15];
			}
		hex[h] = 0;
		Kern::Printf("MD A: %d %02x %d x%d: %s", r.iMs, d[3], r.iLen, r.iRepeat + 1, hex);
		}
	}

// Every request since boot by (resource, message): count, first and last time, channel ("MD H", printed near the end
// of the chord report): a client retrying an unanswered request (2026-11-28: the lag with "cell info display" on)
// shows up as a high count. F3 (RAPIDO pacing) is left out.
struct SReqStat { TUint16 iV; TUint8 iCh; TUint8 iPad; TUint32 iCount, iFirstMs, iLastMs; };
const TInt KReqStats = 48;
static SReqStat ReqStats[KReqStats];
static TInt ReqStatsUsed;
static TUint32 ReqStatsDropped;
static TBool AudioReport;					// md.audio=1: the MD A audio request lines (parked investigation)

static void CountRequest(TUint16 aV, TUint8 aCh)
	{
	const TUint32 now = (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	for (TInt i = 0; i < ReqStatsUsed; i++)
		if (ReqStats[i].iV == aV)
			{
			++ReqStats[i].iCount;
			ReqStats[i].iLastMs = now;
			ReqStats[i].iCh = aCh;
			return;
			}
	if (ReqStatsUsed == KReqStats)
		{
		++ReqStatsDropped;
		return;
		}
	SReqStat& s = ReqStats[ReqStatsUsed++];
	s.iV = aV;
	s.iCh = aCh;
	s.iCount = 1;
	s.iFirstMs = s.iLastMs = now;
	}

void TotoroModemReportHistogram()
	{
	TInt order[KReqStats];
	for (TInt i = 0; i < ReqStatsUsed; i++)
		order[i] = i;
	for (TInt i = 1; i < ReqStatsUsed; i++)		// by count, highest first (insertion sort, 48 at most)
		{
		const TInt k = order[i];
		TInt j = i - 1;
		while (j >= 0 && ReqStats[order[j]].iCount < ReqStats[k].iCount)
			{
			order[j + 1] = order[j];
			--j;
			}
		order[j + 1] = k;
		}
	Kern::Printf("MD H: %d request kinds (F3 left out, %d not counted: table full), busiest first: res/msg count ch first..last ms",
				 ReqStatsUsed, ReqStatsDropped);
	for (TInt i = 0; i < ReqStatsUsed && i < 24; i += 2)
		{
		const SReqStat& a = ReqStats[order[i]];
		if (i + 1 < ReqStatsUsed)
			{
			const SReqStat& b = ReqStats[order[i + 1]];
			Kern::Printf("MD H: %04x x%d ch%d %d..%d | %04x x%d ch%d %d..%d", a.iV, a.iCount, a.iCh, a.iFirstMs,
						 a.iLastMs, b.iV, b.iCount, b.iCh, b.iFirstMs, b.iLastMs);
			}
		else
			Kern::Printf("MD H: %04x x%d ch%d %d..%d", a.iV, a.iCount, a.iCh, a.iFirstMs, a.iLastMs);
		}
	}

static void LogRequest(TUint aPort)
	{
	if (aPort >= 2 || TxShadowLen[aPort] < 10)
		return;
	const TUint8* b = (const TUint8*)TxShadow[aPort];
	LogAudioRequest(aPort, b);
	const TUint16 v = (TUint16)((b[3] << 8) | b[9]);
	if (b[3] != 0xF3)
		CountRequest(v, b[7]);
	if (ModemFirstCount < KModemFirstLog)
		{
		TInt i = 0;
		while (i < ModemFirstCount && ModemFirstLog[i] != v)
			++i;
		if (i == ModemFirstCount)
			ModemFirstLog[ModemFirstCount++] = v;
		}
	if (ModemReqPos && ModemReqLog[(ModemReqPos - 1) % KModemReqLog] == v)
		return;								// repeats collapse (indications, polling)
	ModemReqLog[ModemReqPos++ % KModemReqLog] = v;
	}

static void ReportHeadset();	// with the headset state, below

void TotoroModemReportRequests()
	{
	ReportHeadset();
	for (TInt i = 0; i < ModemFirstCount; i += 8)
		{
		TUint32 v[8];
		for (TInt j = 0; j < 8; j++)
			v[j] = i + j < ModemFirstCount ? ModemFirstLog[i + j] : 0;
		Kern::Printf("MD F: first requests: %04x %04x %04x %04x %04x %04x %04x %04x",
					 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		}
	Kern::Printf("MD P: PP reads %d, last reply (id<<16|value): %08x %08x %08x %08x %08x %08x", sybmodem_pp_reads,
				 sybmodem_pp_entries[0], sybmodem_pp_entries[1], sybmodem_pp_entries[2], sybmodem_pp_entries[3],
				 sybmodem_pp_entries[4], sybmodem_pp_entries[5]);
	for (TUint32 r = 0; r < 4 && r < sybmodem_pp_reads; ++r)
		{
		const TUint8* b = sybmodem_pp_raw[r];
		Kern::Printf("MD P: read %d len %d: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
					 r, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
					 b[16], b[17], b[18], b[19], b[20], b[21], b[22], b[23]);
		}
	const TUint32 n = ModemReqPos < (TUint32)KModemReqLog ? ModemReqPos : (TUint32)KModemReqLog;
	for (TUint32 i = 0; i < n; i += 8)
		{
		TUint32 v[8];
		for (TUint32 j = 0; j < 8; j++)
			v[j] = i + j < n ? ModemReqLog[(ModemReqPos - n + i + j) % KModemReqLog] : 0;
		Kern::Printf("MD R: requests (res<<8|msg): %04x %04x %04x %04x %04x %04x %04x %04x",
					 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		}
	if (AudioReport)
		ReportAudioRequests();
	}

// The last 16 messages the fake modem delivered to channel 7 (the TSY), oldest first: when the TSY dies on a short
// message ("IsiMessage OFFSET Invalid"), the culprit is the last one or close (zz-modem-live-net.patch)
// A copy of the ring taken when c32exe (the TSY's process) dies abnormally (totoro_evtrace.cpp EvKill): its channel
// stays open and keeps getting indications, which would push the culprit out before the reboot chord
struct SDlog { TUint32 iMs; TUint8 iCh, iRes, iId, iLen; TUint8 iD[12]; };
static SDlog DlogSnap[16];
static TUint32 DlogSnapN, DlogSnapMs;

static void DlogCopy(SDlog* aOut, TUint32& aN)
	{
	for (TInt k = 0; k < 16; k++)
		{
		aOut[k].iMs = Modem->dlog[k].ms;
		aOut[k].iCh = Modem->dlog[k].ch;
		aOut[k].iRes = Modem->dlog[k].res;
		aOut[k].iId = Modem->dlog[k].id;
		aOut[k].iLen = Modem->dlog[k].len;
		for (TInt i = 0; i < 12; i++)
			aOut[k].iD[i] = Modem->dlog[k].d[i];
		}
	aN = Modem->dlog_n;
	}

void TotoroModemSnapshotDeliveries(TUint32 aMs)
	{
	if (!Modem || DlogSnapMs)
		return;								// the first death only
	const TInt irq = NKern::DisableAllInterrupts();
	DlogCopy(DlogSnap, DlogSnapN);
	NKern::RestoreInterrupts(irq);
	DlogSnapMs = aMs ? aMs : 1;
	}

static void ReportDlog(const SDlog* aL, TUint32 aTotal, const char* aWhat)
	{
	const TUint32 n = aTotal < 16 ? aTotal : 16;
	Kern::Printf("MD L: %s: %d messages delivered to channel 7 (TSY), last %d:", aWhat, aTotal, n);
	for (TUint32 i = 0; i < n; i++)
		{
		const SDlog& e = aL[(aTotal - n + i) % 16];
		const TUint8* d = e.iD;
		Kern::Printf("MD L: %d ms ch %d %02x %02x len %d: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
					 e.iMs, e.iCh, e.iRes, e.iId, e.iLen, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9],
					 d[10], d[11]);
		}
	}

void TotoroModemReportDeliveries()
	{
	if (!Modem)
		return;
	if (DlogSnapMs)
		{
		Kern::Printf("MD L: c32exe died at %d ms; the ring as it was then:", DlogSnapMs);
		ReportDlog(DlogSnap, DlogSnapN, "at the TSY's death");
		}
	else
		{
		static SDlog now[16];
		TUint32 total;
		DlogCopy(now, total);
		ReportDlog(now, total, "now");
		}
	}

static void HeadsetAsked(TUint aPort, TUint32 aChannel);	// below, with the headset state
static void AccAudioAsked(TUint aPort, TUint32 aChannel, TUint8 aTid, TUint8 aA, TUint8 aB);

static void SniffVibra(TUint aPort)
	{
	LogRequest(aPort);
	if (aPort >= 2 || TxShadowLen[aPort] < 12)
		return;
	const TUint8* b = (const TUint8*)TxShadow[aPort];
	if (b[3] == 0x1C && b[9] == 0x38)
		{
		HeadsetAsked(aPort, TxShadowChannel[aPort]);	// the 39 reply is queued by now; the 1C 37 follows it
		return;
		}
	if (b[3] == 0x1C && b[9] == 0x3A)
		{
		AccAudioAsked(aPort, TxShadowChannel[aPort], b[8], b[10], b[11]);	// no table reply: answered here
		return;
		}
	if (b[3] != 0x1C || b[9] != 0x67)
		return;
	// 5800 SAServer vibra requests (verified in handset logs):
	//   0x80: tactile touch feedback (67 80 0a 0b 00 00 0f) -> short 35 ms pulse
	//   0x40: continuous/ringtone/lock (67 40 <intensity> <03=start|04=stop>; ringtone sends 67 40 00 03)
	if (b[10] != 0x80)
		Kern::Printf("totoro vibra: 1c 67 len %d: %02x %02x %02x %02x", TxShadowLen[aPort], b[10], b[11],
					 TxShadowLen[aPort] >= 13 ? b[12] : 0, TxShadowLen[aPort] >= 14 ? b[13] : 0);
	if (b[10] == 0x80)
		TotoroVibraSet(ETrue, 35);
	else if (b[10] == 0x40 && TxShadowLen[aPort] >= 13)
		TotoroVibraSet(b[12] == 0x03 || (b[12] != 0x04 && b[11] > 0), 5000);
	}

EXPORT_C void TotoroModemWrite(TUint32 aAddr, TUint32 aValue)
	{
	SOp o = { EOpWrite, 0, 0, aValue, NULL, NULL };
	if (!Decode(aAddr, o.iPort, o.iOff))
		return;
	if (o.iPort < 2)
		{
		if (o.iOff >= 0x1000 && o.iOff < 0x1000 + 4 * KTxShadowWords)
			TxShadow[o.iPort][(o.iOff - 0x1000) >> 2] = aValue;
		else if (o.iOff == 0x08)
			TxShadowLen[o.iPort] = aValue;
		else if (o.iOff == 0x04)
			TxShadowChannel[o.iPort] = aValue;
		}
	Run(o);
	if (o.iPort < 2 && o.iOff == 0x0C && aValue == 1)
		SniffVibra(o.iPort);
	}

// Update the canned PN_EM replies with live battery bars (1..7), battery state (1=OK, 2=low),
// and charger state (1=not connected, 2=charging; verified in SAEmService.DLL 0x80977780/77b4/7912):
//   17 0A -> 17 0B: sb 0x16 (bars), sb 0x15 (battery state: 1=OK, 2=low)
//   17 08 -> 17 09: sb 0x13 (charger state: 1=not connected, 2=charging)
// When aSendInd is true, push an unsolicited 0x17 0x21 (EM_IND) to every channel subscribed to it.
void TotoroModemSetBattery(TUint8 aBars, TUint8 aChg, TBool aSendInd)
	{
	if (!Modem || !ModemReady || !Modem->replies)
		return;
	const TUint8 battState = (aBars > 1) ? 0x01 : 0x02;
	TInt sent = 0;
	const TInt irq = NKern::DisableAllInterrupts();
	for (TUint i = 0; i < Modem->nreplies; ++i)
		{
		ModemReply& r = Modem->replies[i];
		if (r.res == 0x17 && r.req == 0x0A && r.resp == 0x0B && r.len >= 10 &&
			r.data[2] == 0x16 && r.data[6] == 0x15)
			{
			r.data[5] = aBars;
			r.data[8] = battState;
			}
		else if (r.res == 0x17 && r.req == 0x08 && r.resp == 0x09 && r.len >= 6 &&
				 r.data[2] == 0x13)
			{
			r.data[4] = aChg;
			}
		}
	if (aSendInd)
		{
		for (TUint port = 0; port < MODEM_PORTS; ++port)
			{
			ModemPort& p = Modem->port[port];
			for (TUint ch = 0; ch < MODEM_CHANNELS; ++ch)
				{
				TUint32 key = Modem->chan_key[port][ch];
				if (!key || p.count >= MODEM_FIFO)
					continue;
				ModemChannel& c = Modem->ch[port * MODEM_HANDLES + (CH_HANDLE(key) % MODEM_HANDLES)];
				TBool sub = EFalse;
				for (TUint j = 0; j + 1 < c.subs_len; j += 2)
					if (c.subs[j] == 0x17 && c.subs[j + 1] == 0x21)
						{ sub = ETrue; break; }
				if (!sub)
					continue;
				ModemFrame& f = p.fifo[(p.head + p.count) % MODEM_FIFO];
				f.kind = 1;		// RX_DELIVER
				f.channel = key & 0xFFFFu;
				f.len = 28;
				// SAEmService.DLL 0x809779de: Get16bit(10) bit 3 (0x08) = sb 0x16/0x15,
				// bit 2 (0x04) = sb 0x13 (charger state); sub-blocks start at offset 16.
				const TUint8 m[28] = {
					0x00, 0x6C, 0x00, 0x17, 22, 0x00, (TUint8)ch, 0x00,
					0x00, 0x21, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x03,
					0x16, 0x04, 0x07, aBars,
					0x15, 0x04, battState, 0x00,
					0x13, 0x04, aChg, 0x00
				};
				memcpy(f.data, m, 28);
				++p.count;
				if (p.int_enable)
					SyborgInterrupt::SetVirtual(EIntModem0 + (TInt)port, ETrue);
				++sent;
				}
			}
		}
	NKern::RestoreInterrupts(irq);
	if (aSendInd && sent > 0)
		Kern::Printf("totoro batt: sent EM_IND 17 21 (bars=%d st=%d chg=%d) to %d ch", aBars, battState, aChg, sent);
	}

// ---- 3.5 mm headset -> S60's accessory framework (FM Radio refuses to start without one)
// SAServer's SAAccessoryService.DLL (5800 31.0.101) asks PN_ACCESSORY 1C 38 at start-up and takes 1C 37
// indications; both carry the same body, parsed at 0x8097527c / 0x8097535c into the call 0x80975106:
//   [10] type, [11], u32 BE [12..15], [16], [17] must be 1, [19] sub-block count.
//   u32 1 -> nothing connected (the shared table's answer); u32 2 -> another "nothing" state; any other u32 decodes
//   [10]: 0 -> code 2, 1 -> 4, 2 -> 3, 3 -> 8, 4 -> 9, 6 -> 5, 0x80 -> 10 (u32 4 / 8 force 7 / 6).
// AccessoryAdaptation.DLL (the ASY, 0x8097277a, switch on code - 2) turns code 2 into device type 1 = KDTHeadset
// (code 3 -> 2 car kit, code 10 -> 0x200 AV device). So "headset in" = [10] 0, u32 0; "out" = u32 1.
// Verified in qembian's 5800 under gdb (2026-11-29): 39 "out" then a tid-0 37 "in" -> ASY 0x80972bc2 (event 0x101),
// type switch index 0 (KDTHeadset), AccControl #46 (connect). OPEN: the unplug. 0x809748ee drops a 37 whose
// state is 1 (u32 1), so a 37 "out" probably disconnects nothing; the ASY disconnects on event 0x100
// (AccControl #10, 0x80972d94); which 37 body makes SA send 0x100 (u32 2 = state 3?) is untested.
// Only the 1C 37 indication reaches the accessory framework: SAAccessoryService's dispatcher sends a 37 through
// 0x809748ee, which stores the state and, unless it is 1 (nothing), tells the ASY when the accessory data changed
// (SAServer event 0x10007, which AccessoryAdaptation 0x80972bc2 turns into a connected accessory). A 39 reply only
// stores the state (0x809748b0, no event): seen in qembian's 5800 under gdb, the boot-time 1C 38 answered "in"
// left the ASY with nothing but its init events (0x10006 2 and 8). A real modem follows with an indication when the
// plug state differs from what was asked, so every 1C 38 here is followed by a 1C 37 with the current state, to the
// asking channel (SAServer's) as well as to subscribers. FM Radio's start asks 1C 38 again (handset 2026-11-29).
// [V offsets and branches by objdump and gdb; I the meaning of [11]/[16], left 0]
// Board config acc.headset (default 0, off): with it on, S60 sees the headset (icon), but with the headset in the
// audio server plays ~3 s and then writes silence, and FM Radio still refuses (handset 2026-11-29). Off: no 1C 37,
// and the headphones work through the kernel's own GPIO 33 routing as before.
static TBool AccReport;
static TBool HeadsetWanted;					// last state from totoro_audio.cpp
static TBool HeadsetApplied;
static TBool HeadsetAppliedValid;
static TUint32 HeadsetAsks, HeadsetInds, HeadsetLastSent, HeadsetLastAskMs, HeadsetLastIndMs, HeadsetChanges;
static TUint8 HeadsetLastObj;

static void HeadsetBody(TUint8* aB, TBool aIn)		// the 10 bytes from [10]
	{
	static const TUint8 KOut[10] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00 };
	memcpy(aB, KOut, 10);
	if (aIn)
		aB[5] = 0x00;		// u32 0: decode [10] = 0 -> wired headset
	}

// aSendInd: 1C 37 to subscribers and, with aAskedPort < MODEM_PORTS, to ISC channel aAskedCh on that port
static TInt ApplyHeadsetLocked(TBool aIn, TBool aSendInd, TUint aAskedPort = MODEM_PORTS, TUint32 aAskedCh = 0)
	{
	// The 39 reply stays the shared table's "nothing connected": SAAccessoryService stores a 39's data, and a 37
	// with the same data afterwards is no change, so no event (qembian 5800 under gdb, 2026-11-29). Only the 37
	// carries the live state.
	TUint8 body[10];
	HeadsetBody(body, aIn);
	if (!aSendInd || !AccReport)
		return 0;
	TInt sent = 0;
	for (TUint port = 0; port < MODEM_PORTS; ++port)
		{
		ModemPort& p = Modem->port[port];
		for (TUint ch = 0; ch < MODEM_CHANNELS; ++ch)
			{
			TUint32 key = Modem->chan_key[port][ch];
			if (!key || p.count >= MODEM_FIFO)
				continue;
			ModemChannel& c = Modem->ch[port * MODEM_HANDLES + (CH_HANDLE(key) % MODEM_HANDLES)];
			TBool sub = (port == aAskedPort && (key & 0xFFFFu) == (aAskedCh & 0xFFFFu));
			for (TUint j = 0; !sub && j + 1 < c.subs_len; j += 2)
				if (c.subs[j] == 0x1C && c.subs[j + 1] == 0x37)
					sub = ETrue;
			if (!sub)
				continue;
			ModemFrame& f = p.fifo[(p.head + p.count) % MODEM_FIFO];
			f.kind = 1;		// RX_DELIVER
			f.channel = key & 0xFFFFu;
			f.len = 20;
			TUint8 m[20] = { 0x00, 0x6C, 0x00, 0x1C, 20 - 6, 0x00, (TUint8)CH_NUM(key), 0x00, 0x00, 0x37 };
			memcpy(m + 10, body, 10);
			memcpy(f.data, m, 20);
			++p.count;
			if (p.int_enable)
				SyborgInterrupt::SetVirtual(EIntModem0 + (TInt)port, ETrue);
			++sent;
			}
		}
	return sent;
	}

// from totoro_audio.cpp (DFC or set-up); before the core is up the state is kept and applied by TotoroModemInit
void TotoroModemSetHeadset(TBool aIn)
	{
	HeadsetWanted = aIn;
	if (!Modem || !ModemReady || !Modem->replies)
		return;
	if (HeadsetAppliedValid && HeadsetApplied == aIn)
		return;
	const TBool ind = HeadsetAppliedValid;
	const TInt irq = NKern::DisableAllInterrupts();
	const TInt sent = ApplyHeadsetLocked(aIn, ind);
	NKern::RestoreInterrupts(irq);
	HeadsetApplied = aIn;
	HeadsetAppliedValid = ETrue;
	if (ind)
		{
		++HeadsetChanges;
		HeadsetInds += sent;
		HeadsetLastSent = sent;
		HeadsetLastIndMs = (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
		}
	Kern::Printf("totoro acc: headset %s (%s1C 37 to %d ch)", aIn ? "in" : "out",
				 ind ? "" : "start-up, no ", sent);
	}

// SniffVibra saw a 1C 38 (its 39 reply already queued): follow it with a 1C 37 carrying the current state
static void HeadsetAsked(TUint aPort, TUint32 aChannel)
	{
	if (!Modem || !ModemReady || !Modem->replies)
		return;
	const TBool in = HeadsetAppliedValid ? HeadsetApplied : HeadsetWanted;
	const TInt irq = NKern::DisableAllInterrupts();
	const TInt sent = ApplyHeadsetLocked(in, ETrue, aPort, aChannel);
	NKern::RestoreInterrupts(irq);
	++HeadsetAsks;
	HeadsetInds += sent;
	HeadsetLastSent = sent;
	HeadsetLastObj = (TUint8)CH_NUM(aChannel);
	HeadsetLastAskMs = HeadsetLastIndMs = (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	Kern::Printf("totoro acc: 1C 38 on ch %d port %d -> 1C 37 headset %s to %d ch", CH_NUM(aChannel), aPort,
				 in ? "in" : "out", sent);
	}

// PN_ACCESSORY 1C 3A {a, b} -> 1C 3B {a, b}: the audio path to the accessory. Lac.DLL sends it through Aamm.DLL
// ord 60 (0x807fb8ea: res 1C, id 3A, [10] a, [11] b) when the output device becomes 0x20, the wired accessory
// ({1, 1}, handset 2026-11-29), and {0, 1} when it leaves it (Lac 0x809273aa / 0x809273f4). Aamm's 1C dispatcher
// (0x807fb9c6) hands a 3B's [10] to its observer (vtable +12, 0x807fb994). Unanswered, the music stream stalled
// whenever the headset was in (AU R loudness: data only while it was out). The answer echoes the request [I].
static TUint32 AccAudioAsks;
static TUint8 AccAudioLast[2];

static void AccAudioAsked(TUint aPort, TUint32 aChannel, TUint8 aTid, TUint8 aA, TUint8 aB)
	{
	if (!Modem || !ModemReady || aPort >= MODEM_PORTS)
		return;
	TInt sent = 0;
	const TInt irq = NKern::DisableAllInterrupts();
	ModemPort& p = Modem->port[aPort];
	for (TUint ch = 0; ch < MODEM_CHANNELS && !sent; ++ch)
		{
		const TUint32 key = Modem->chan_key[aPort][ch];
		if (!key || (key & 0xFFFFu) != (aChannel & 0xFFFFu) || p.count >= MODEM_FIFO)
			continue;
		ModemFrame& f = p.fifo[(p.head + p.count) % MODEM_FIFO];
		f.kind = 1;		// RX_DELIVER
		f.channel = key & 0xFFFFu;
		f.len = 12;
		const TUint8 m[12] = { 0x00, 0x6C, 0x00, 0x1C, 12 - 6, 0x00, (TUint8)CH_NUM(key), 0x00, aTid, 0x3B, aA, aB };
		memcpy(f.data, m, 12);
		++p.count;
		if (p.int_enable)
			SyborgInterrupt::SetVirtual(EIntModem0 + (TInt)aPort, ETrue);
		sent = 1;
		}
	NKern::RestoreInterrupts(irq);
	++AccAudioAsks;
	AccAudioLast[0] = aA;
	AccAudioLast[1] = aB;
	Kern::Printf("totoro acc: 1C 3A %02x %02x on ch %d -> 1C 3B %s", aA, aB, CH_NUM(aChannel), sent ? "sent" : "NOT SENT");
	}

// reboot chord ("AC R"): survives the 8 KB ring
static void ReportHeadset()
	{
	Kern::Printf("AC R: acc.headset %d; 1C 3A asks %d, last %02x %02x (answered 3B, echoed)", AccReport, AccAudioAsks,
				 AccAudioLast[0], AccAudioLast[1]);
	Kern::Printf("AC R: headset now %s (applied %s), 1C 38 asks %d (last %d ms, ch %d), plug changes %d, 1C 37 sent %d (last %d ms to %d ch)",
				 HeadsetWanted ? "in" : "out", HeadsetAppliedValid ? (HeadsetApplied ? "in" : "out") : "-",
				 HeadsetAsks, HeadsetLastAskMs, HeadsetLastObj, HeadsetChanges, HeadsetInds, HeadsetLastIndMs,
				 HeadsetLastSent);
	}

// ---- self-test (board config modem.selftest=1): what iscpeer.inl does, from a
// DFC, ~2 s after boot. Sync reply (MTC_STATE_QUERY_REQ -> 0x65, held: no
// interrupt), then an async one (RAPIDO 0xF3/0x34 -> 0x35 after
// audio.ring_units * 5 ms) through the timer and the virtual interrupt.
// Result in crumb word 54: bit0 id, bit1 sync reply, bit2 no irq while held,
// bit3 async reply via irq; bits 16..23 frames, 24..31 latency in ticks.

const TInt KCrumbModemTest = 54;
enum { KMTxChannel = 0x04, KMTxLen = 0x08, KMTxGo = 0x0C, KMRxCount = 0x10, KMRxChannel = 0x14,
	KMRxLen = 0x18, KMRxKind = 0x1C, KMRxPop = 0x20, KMIntEnable = 0x24, KMTxBuf = 0x1000, KMRxBuf = 0x1800 };

static TUint32 StResult, StFrames, StStartTick;
static TBool StDone, StSawSync;
static NTimer* StTimer;
static NTimer* StTimeoutTimer;
static TDfc* StStartDfc;
static TDfc* StDrainDfc;
static TDfc* StTimeoutDfc;

static TUint32 MRead(TInt aOff) { return TotoroModemRead(KHwBaseModem + aOff); }
static void MWrite(TInt aOff, TUint32 aValue) { TotoroModemWrite(KHwBaseModem + aOff, aValue); }

static void StSend(TInt aKind, const TUint8* aData, TInt aLen)
	{
	for (TInt i = 0; i < aLen; i += 4)
		{
		TUint32 w = 0;
		for (TInt k = 0; k < 4 && i + k < aLen; ++k)
			w |= (TUint32)aData[i + k] << (8 * k);
		MWrite(KMTxBuf + i, w);
		}
	MWrite(KMTxChannel, 1 << 8 | 1);		// handle 1, ISC channel 1
	MWrite(KMTxLen, aLen);
	MWrite(KMTxGo, aKind);
	}

// pops every queued frame; returns the msgid of the last delivered one (-1: none)
static TInt StDrain(const char* aWhen)
	{
	TInt last = -1;
	while (MRead(KMRxCount))
		{
		TInt kind = MRead(KMRxKind), ch = MRead(KMRxChannel), len = MRead(KMRxLen);
		TUint8 m[64];
		TInt n = len < (TInt)sizeof(m) - 1 ? len : (TInt)sizeof(m) - 1;
		for (TInt i = 0; i < n; i += 4)
			{
			TUint32 w = MRead(KMRxBuf + i);
			for (TInt k = 0; k < 4 && i + k < n; ++k)
				m[i + k] = (TUint8)(w >> (8 * k));
			}
		MWrite(KMRxPop, 1);
		++StFrames;
		if (kind == 2)
			{
			m[n] = 0;
			Kern::Printf("totoro modem test %s: log \"%s\"", aWhen, m);
			continue;
			}
		Kern::Printf("totoro modem test %s: kind %d ch %x len %d: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
					 aWhen, kind, ch, len, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9],
					 n > 10 ? m[10] : 0, n > 11 ? m[11] : 0);
		if (len >= 10)
			last = m[9];
		if (len >= 10 && m[3] == 0x15 && m[9] == 0x65)
			StSawSync = ETrue;
		}
	return last;
	}

static void StFinish(const char* aWhy)
	{
	if (StDone)
		return;
	StDone = ETrue;
	Interrupt::Disable(EIntModem0);
	Interrupt::Unbind(EIntModem0);
	StSend(4, NULL, 0);	// TX_CLOSE
	MWrite(KMIntEnable, 0);
	StResult |= (StFrames & 0xff) << 16;
	VarCrumb(KCrumbModemTest, StResult);
	Kern::Printf("totoro modem test: %s (result %08x: id %d sync %d held %d async-irq %d, %d frames)",
				 aWhy, StResult, StResult & 1, (StResult >> 1) & 1, (StResult >> 2) & 1, (StResult >> 3) & 1,
				 StFrames);
	}

static void StIsr(TAny*)
	{
	Interrupt::Disable(EIntModem0);
	if (!StDrainDfc->iDfcQ)
		StDrainDfc->SetDfcQ(Kern::DfcQue0());
	StDrainDfc->Add();
	}

static void StDrainDfcFn(TAny*)
	{
	if (StDone)
		return;
	TUint32 lat = NKern::TickCount() - StStartTick;
	TInt id = StDrain("irq");
	if (id == 0x35)
		{
		StTimeoutTimer->Cancel();
		StResult |= 8 | (lat > 255 ? 255 : lat) << 24;
		StFinish("PASS");
		return;
		}
	Interrupt::Enable(EIntModem0);
	}

static void StTimeoutDfcFn(TAny*)
	{
	StFinish("FAIL: no async reply in 2 s");
	}

static void StTimerFn(TAny* aDfc)		// timer IDFC: on to DfcQue0
	{
	TDfc* d = (TDfc*)aDfc;
	if (!d->iDfcQ)
		d->SetDfcQ(Kern::DfcQue0());
	d->Add();
	}

static void StStartDfcFn(TAny*)
	{
	TUint32 id = MRead(0);
	Kern::Printf("totoro modem test: id %08x (expect %08x)", id, SYBMODEM_ID);
	if (id == SYBMODEM_ID)
		StResult |= 1;
	TInt r = Interrupt::Bind(EIntModem0, StIsr, NULL);
	if (r != KErrNone)
		{
		Kern::Printf("totoro modem test: Bind %d", r);
		StFinish("FAIL: bind");
		return;
		}
	MWrite(KMIntEnable, 1);
	Interrupt::Enable(EIntModem0);
	StSend(3, NULL, 0);						// TX_OPEN
	// MTC_STATE_QUERY_REQ: media 0, to the modem (dev 0) from APE (0x6c), res 0x15,
	// length 6 (12 - 6), objects 0/1, tid 0x42, msgid 0x02, two filler bytes
	static const TUint8 q[12] = { 0x00, 0x00, 0x6c, 0x15, 0x06, 0x00, 0x00, 0x01, 0x42, 0x02, 0x00, 0x00 };
	StSend(1, q, sizeof(q));
	if (!(SyborgInterrupt::VirtLevel & 1))
		StResult |= 4;						// frames from our own send: held, no interrupt
	StDrain("sync");
	if (StSawSync)
		StResult |= 2;						// MTC_STATE_QUERY_RESP came back within the send
	// RAPIDO DSP data written (0xF3/0x34): {u16 stream type, u32 position}, answered later
	static const TUint8 d[16] = { 0x00, 0x00, 0x6c, 0xf3, 0x0a, 0x00, 0x00, 0x01, 0x43, 0x34,
								  0x00, 0x07, 0x00, 0x00, 0x10, 0x00 };
	StStartTick = NKern::TickCount();
	StSend(1, d, sizeof(d));
	if (StDrain("after-async-send") == 0x35)
		Kern::Printf("totoro modem test: 0x35 came back at once (audio.ring_units missing?)");
	StTimeoutTimer->OneShot(NKern::TimerTicks(2000));
	}

static void SelfTestStart()
	{
	// DFC queue 0 is set at first use: it may not exist yet at Init3
	StStartDfc = new TDfc(&StStartDfcFn, NULL, 1);
	StDrainDfc = new TDfc(&StDrainDfcFn, NULL, 1);
	StTimeoutDfc = new TDfc(&StTimeoutDfcFn, NULL, 1);
	if (!StStartDfc || !StDrainDfc || !StTimeoutDfc)
		return;
	StTimer = new NTimer(&StTimerFn, StStartDfc);
	StTimeoutTimer = new NTimer(&StTimerFn, StTimeoutDfc);
	if (!StTimer || !StTimeoutTimer)
		return;
	VarCrumb(KCrumbModemTest, 0x80000000u);		// armed
	StTimer->OneShot(NKern::TimerTicks(2000));
	}

// ---- set-up (Syborg::Init3)

static TInt ConfigInt(const char* aKey, TInt aDefault)
	{
	TInt klen = 0;
	while (aKey[klen])
		++klen;
	for (const char* p = ModemConfig; *p; )
		{
		TInt k = 0;
		while (k < klen && p[k] == aKey[k])
			++k;
		if (k == klen && p[k] == '=')
			{
			TInt v = 0;
			for (p += k + 1; *p >= '0' && *p <= '9'; ++p)
				v = v * 10 + (*p - '0');
			return v;
			}
		while (*p && *p != ';')
			++p;
		if (*p == ';')
			++p;
		}
	return aDefault;
	}

TInt TotoroModemInit()
	{
	const volatile TUint8* cfg = (const volatile TUint8*)(KHwSVPPlatformDevice + 0x400);
	TInt i = 0;
	// The phone's own Wi-Fi MAC (WLANMAC.TXT) goes first: the core's modem_config takes the first match, so it
	// overrides a modem.wlan_mac in the board config, and wlanhwinit gets the address the chip is given
	TUint8 mac[6];
	if (TotoroWifiStagedMac(mac))
		{
		static const char KKey[] = "modem.wlan_mac=";
		static const char KHex[] = "0123456789abcdef";
		for (TInt k = 0; KKey[k]; ++k)
			ModemConfig[i++] = KKey[k];
		for (TInt k = 0; k < 6; ++k)
			{
			ModemConfig[i++] = KHex[mac[k] >> 4];
			ModemConfig[i++] = KHex[mac[k] & 15];
			}
		ModemConfig[i++] = ';';
		}
	for (TInt j = 0; i < (TInt)sizeof(ModemConfig) - 1 && cfg[j]; ++i, ++j)
		ModemConfig[i] = (char)cfg[j];
	ModemConfig[i] = 0;

	Modem = (SyborgModemState*)Kern::AllocZ(sizeof(SyborgModemState));
	PowerDfc = new TDfc(&PowerDfcFn, NULL, 1);	// queue set at first use
	if (!Modem || !PowerDfc)
		return KErrNoMemory;
	sybmodem_init(Modem, &ModemHost, NULL, ModemConfig);
	for (TInt t = 0; t < MODEM_LATE; ++t)
		Modem->late[t].timer = new SybModemTimer(&sybmodem_late_fire, &Modem->late[t]);
	Modem->power_timer = new SybModemTimer(&sybmodem_power_fire, Modem);
	Modem->sms_timer = new SybModemTimer(&sybmodem_sms_fire, Modem);
	for (TInt t = 0; t < MODEM_LATE; ++t)
		if (!Modem->late[t].timer)
			return KErrNoMemory;
	if (!Modem->power_timer || !Modem->sms_timer)
		return KErrNoMemory;
	// live network indications (cp.live, default 1): first check 30 s after boot, then every 2 s
	AudioReport = ConfigInt("md.audio", 0) != 0;
	AccReport = ConfigInt("acc.headset", 0) != 0;
	LiveNetOn = ConfigInt("cp.live", 1) != 0;
	Modem->live_net = HostLiveNet;
	Modem->ussd_send = HostUssdSend;
	Modem->ussd_take = HostUssdTake;
	if (LiveNetOn)
		{
		Modem->net_timer = new SybModemTimer(&sybmodem_net_fire, Modem);
		if (Modem->net_timer)
			HostTimerMod(NULL, Modem->net_timer, 30000);
		}

	TInt replies = 0;
	TInt len = sizeof(KModemReplies);
	if (len > 1)
		{
		char* text = (char*)Kern::Alloc(len);	// parsed in place
		if (!text)
			return KErrNoMemory;
		memcpy(text, KModemReplies, len);
		replies = sybmodem_load_replies(Modem, text);
		if (replies < 0)
			return KErrNoMemory;
		}
	sybmodem_reset(Modem);
	ModemReady = ETrue;
	TotoroModemSetHeadset(HeadsetWanted);	// the start-up answer to 1C 38 (no indication)
	Kern::Printf("totoro modem: core up, %d replies, state %d bytes, config %d bytes", replies,
				 sizeof(SyborgModemState), i);
	if (ConfigInt("modem.selftest", 0))
		SelfTestStart();
	return KErrNone;
	}
