// totoro (Samsung GT-S5360, symbian-s5360): the BCM21553 modem CPU (CP) and its IPC shared memory: a probe, and a
// first request. Original code (MIT). Protocol facts: docs/drivers/cp-ipc.md (from live snapshots and a reading of
// the Linux fuse_ipc / fuse_rpc sources; nothing copied).
//
// The Android kernel starts the CP and configures IPC with it; Symbian comes up by kexec from that kernel, so the
// CP is running with the shared memory at 0x81400000 configured on both sides and an idle AP half left behind by
// the dead kernel (its pool of 32 CAPI2 buffers, all free). This file:
//  - probe (cp.probe, default 1): at boot and once a second, the handshake words, crash code and the four FIFOs;
//  - ping (cp.ping, default 1; seconds after boot in cp.ping_s, default 20): validates that state, adopts the AP pool
//    in place (nothing of the CP's is written), sends one SYS RPC request the CP answered for Linux
//    (MSG_HAL_ADC_CTRL_REQ, ADC channel 1), and from then on drains every second what the CP sends to the AP:
//    RPC messages are decoded (ACK, response) and CP log buffers' text is kept; every CP buffer goes straight back.
// Reboot chord: "CP R" lines. Nothing here runs in interrupt handlers; the work is a 1 s timer callback.

#include <syborg_priv.h>

const TPhysAddr KIpcPhys = 0x81400000;		// IPC shared memory, 2 MB (no DPRAM on totoro)
const TUint32 KIpcSize = 0x200000;
const TPhysAddr KCpImagePhys = 0x80300000;	// CP_START_ADDR
const TUint32 KCpMarkerOff = 0x20, KCpMarker = 0xBABEFACE;

// control block (LE words; CPU index 0 = CP, 1 = AP)
const TUint32 KOffPsApAccess = 0x04;		// CP spins while this is set: must stay 0
const TUint32 KOffInitCp = 0x18, KOffInitAp = 0x1C, KOffCrash = 0x20, KOffCrashDump = 0x24;
const TUint32 KOffAllocCp = 0x28, KOffAllocAp = 0x2C, KOffBufsCp = 0x30, KOffBufsAp = 0x34;
// FIFOs {read, write, count, hwm, slots[1024]}: send FIFOs by destination, free FIFOs by owner
const TUint32 KFifoToCp = 0x38, KFifoCpFree = 0x1048, KFifoToAp = 0x2058, KFifoApFree = 0x3068;
const TUint32 KFifoSlots = 0x10, KFifoMask = 0x3FF;
const TUint32 KOffEndpoints = 0x4078, KOffFirstPool = 0x4148, KOffProps = 0x16550, KOffSize = 0x16650;
const TUint32 KPropCpRpcReady = 34;
const TUint32 KSmInitialised = 0x12345678, KSmConfigured = 0x12344321;
const TUint32 KCpuCp = 1, KCpuAp = 2, KEpCapi2App = 1, KEpCapi2Cp = 2, KEpLogApps = 5;
// pool record / buffer header
const TUint32 KPoolCpu = 0x00, KPoolFreeQItem = 0x0C, KPoolSrc = 0x1C, KPoolDst = 0x20, KPoolNext = 0x2C;
const TUint32 KPoolMaxData = 0x30, KPoolMaxHdr = 0x34, KPoolMaxBufs = 0x48, KPoolRecord = 0x6C;
const TUint32 KBufItem = 0x08, KBufPool = 0x0C, KBufStart = 0x10, KBufDataOff = 0x14, KBufDataSize = 0x18;
const TUint32 KBufHdrSize = 0x1C, KBufUser = 0x24, KBufStatus = 0x28, KBufHeader = 0x3C;
const TUint32 KBufFree = 0, KBufSent = 2;
// INTC bank 2 (IRQ 64..95): raw status, software set (A2C = IRQ 94), software clear (C2A = IRQ 95)
const TUint32 KIntcBank2 = 0x180, KIntcIsr = 0x04, KIntcSwir = 0x24, KIntcSicr = 0x28;
const TUint32 KIrqA2CBit = 1u << 30, KIrqC2ABit = 1u << 31;
// RPC (XDR, big-endian words)
const TUint32 KMsgAdcReq = 0x4B32, KMsgAdcRsp = 0x4B33, KMsgAck = 0x3FFE, KPingTid = 0x100;
// CAPI2: MSG_SYSPARAM_GET_SW_VERSION_REQ/RSP (taskmsgs.h, MSG_GRP_CAPI2_GEN_0 + 0x108/0x109); AP client ids start
// at 64 (the first one KRIL would get), dialog ids are 0x80000000 | n
const TUint32 KMsgSwVerReq = 0x4108, KMsgSwVerRsp = 0x4109, KSwTid = 0x101, KCapi2Client = 64;
// radio on (cp.radio, default 1): requests with empty bodies only, one at a time (response id = request id + 1)
const TUint32 KMsgGetState = 0x4044, KMsgPowerNoRf = 0x4012, KMsgSimPresent = 0x4060, KMsgPinStatus = 0x408C;
const TUint32 KMsgPowerUp = 0x4016, KMsgRxLevel = 0x4048;
// unsolicited indications (RESPONSE, tid 0, client 0)
const TUint32 KIndRssi = 0x0204, KIndRegGsm = 0x0206, KIndRegGprs = 0x0207, KIndNetName = 0x0209, KIndSimDet = 0x0C80;
// requests the CP sends the AP (SYS RPC, sys_gen_mids.i); Linux's answers: bcm_cp_cmd_handler.c
const TUint32 KReqCpps = 0x4B02, KReqPedestal = 0x4B04, KReqSimReady = 0x4B06, KReqActivateSim = 0x4B08;
const TUint32 KCppsPass = 0, KCppsFileOpFail = 4;	// load: "no NVS file (maybe first boot)", the CP starts from defaults
// CAPI2 requests from the CP: MSG_SIMLOCK_GET_STATUS_REQ (the AP owns SIM-lock policy; KRIL answers all open)
const TUint32 KReqSimLock = 0x41DC, KRspSimLock = 0x41DF;
// the CP's crash summary: both asserts so far pointed CrashDump here; mapped read-only at boot
const TPhysAddr KCpDumpPage = 0x80C09000;

static DPlatChunkHw* IpcChunk;
static DPlatChunkHw* CpChunk;
static DPlatChunkHw* DumpChunk;
static volatile const TUint32* DumpPage;
static volatile TUint32* Ipc;
static TLinAddr IpcBase;
static TUint32 CpMarker;
static TBool CpRan;

struct SCpSnap
	{
	TUint32 iInitCp, iInitAp, iCrash, iCrashDump, iAllocCp, iAllocAp, iBufsCp, iBufsAp;
	TUint32 iFifo[4][4];
	TUint32 iIsr2;
	TUint32 iMs;
	};
static SCpSnap Boot, Last;
static TUint32 Samples, CpSendMoves, FirstSendMs, LastSendMs, CrashChanges, InitChanges, Irq95FirstMs;
static NTimer* CpTimer;

// ping state
static TInt PingAt = -1;					// sample number to send at; -1 off
static TInt PingErr;						// 0 not yet, 1 sent, < 0 refused (check that failed)
static TUint32 PingPool, PingBuf, PingMs, PingConsumedMs, PingReturnedMs, PingDoorbell;
static TUint32 RxCount, RxRpc, RxLog, RxOther, RxBad, RxAckMs, RxRspMs, AdcValue, AdcResult, ApReturned;
struct SRx { TUint32 iMs, iBuf, iDst, iSize, iW[12]; };
const TInt KRxKeep = 6;
static SRx RxLog6[KRxKeep];
static char LogText[400];
static TInt LogLen;
// the CAPI2 step: sent 5 s after the ADC response
static TInt SwErr;							// 0 not yet, 1 sent, < 0 not sent
static TBool Capi2On;						// cp.capi2 (default 1), read at init
// the radio step: a list of empty-body CAPI2 requests run one at a time
enum TRadioStep { ERsState, ERsNoRf, ERsSimPresent, ERsPin, ERsPowerUp, ERsRxLevel, ERsSteps };
static const TUint32 KRadioMsg[ERsSteps] = { KMsgGetState, KMsgPowerNoRf, KMsgSimPresent, KMsgPinStatus, KMsgPowerUp,
											   KMsgRxLevel };
struct SStep { TUint32 iSentMs, iRspMs, iResult, iW15, iW16, iCount; };
static SStep Steps[ERsSteps];
static TBool RadioOn;						// cp.radio (default 1), read at init
static TInt RadioStep = -1;					// current step, -1 not started, ERsSteps finished
static TUint32 RadioTid, RadioWaitMs, Dialog = 1, NextRxMs;
static TBool RadioWaiting;
// indications
static TUint32 IndRssi, IndRegGsm, IndRegGprs, IndName, IndSimDet, IndOther, IndLastOther, CpRequests;
static TUint32 RegGsmW[28], RssiW[20], SimDetW[20];
// the live network for the fake modem's PN_NETWORK replies (TotoroCpNetState; totoro_modem.cpp HostLiveNet)
static TUint8 NetReg = 0x04;				// ISI NET_REG_STATUS: searching until the first registration
static TUint8 NetPlmn[3];
static TUint16 NetLac;
static TUint32 NetCi, NetRxLev = 0xFF;		// RXLEV 0..63, 0xFF unknown (a later 0xFF keeps the last level)
static TUint32 NetRegUpdates, NetRssiUpdates;
// operator name: MSG_MS_PLMN_NAME_REQ 0x4042 {raw mcc, raw mnc, lac, ucs2 0} once per registered PLMN
const TUint32 KMsgPlmnName = 0x4042, KNameTid = 0x1F0;
static TUint32 NetRawMcc, NetRawMnc, NameAskedFor = 0xFFFFFFFF, NameSentMs, NameRspMs, NameCoding, NameType;
static char NetName[16];
// USSD (PN_SS 06 04/05/06 <-> CAPI2 SS): MSG_SS_SENDUSSDCONNECTREQ_REQ 0x3B22 / SENDUSSDDATA 0x3B24 -> 0x0B01/0x0B00
const TUint32 KMsgUssdConnect = 0x3B22, KMsgUssdData = 0x3B24, KMsgUssdEnd = 0x3B28, KMsgUssdEndRsp = 0x3B29;
const TUint32 KMsgUssdDataInd = 0x0B00, KMsgUssdDataRsp = 0x0B01, KMsgUssdEndInd = 0x0B02, KMsgUssdCallIdxInd = 0x0B03;
static TUint8 UssdCallIndex = 0xFF;
static TUint32 UssdTid = 0x200, UssdTxCount, UssdRxCount, UssdLastSvc, UssdLastErr;
static TBool UssdTxPending, UssdRxReady;
static TUint8 UssdTxType, UssdTxLen, UssdTxStr[161];
static TUint8 UssdRxDcs, UssdRxType, UssdRxLen, UssdRxBuf[160];
static TUint8 NetNameLen;
// requests from the CP and what we answered
struct SCpReq { TUint32 iMs, iMsg, iTid, iB0, iB1, iB2, iB3, iAnswer; };
const TInt KCpReqKeep = 10;
static SCpReq CpReqLog[KCpReqKeep];
static TUint32 CpReqAnswered, CpReqUnknown;
static TUint32 SwMs, SwBuf, SwAckMs, SwRspMs, SwSize;
static TUint32 SwW[24];
static char SwText[80];

static TUint32 NowMs()
	{
	return (TUint32)(((TUint64)SyborgInterrupt::TickCount * 1000) >> 10);
	}

static TUint32 W(TUint32 aOff)
	{
	return Ipc[aOff >> 2];
	}

static void Put(TUint32 aOff, TUint32 aV)
	{
	Ipc[aOff >> 2] = aV;
	}

static TUint32 Be(TUint32 aOff)
	{
	const volatile TUint8* p = (const volatile TUint8*)(IpcBase + aOff);
	return ((TUint32)p[0] << 24) | ((TUint32)p[1] << 16) | ((TUint32)p[2] << 8) | p[3];
	}

static void PutBe(TUint32 aOff, TUint32 aV)
	{
	Put(aOff, ((aV & 0xFF) << 24) | ((aV & 0xFF00) << 8) | ((aV >> 8) & 0xFF00) | (aV >> 24));
	}

static volatile TUint32& Intc(TUint32 aOff)
	{
	return *(volatile TUint32*)(KHwBaseIntc + KIntcBank2 + aOff);
	}

static TBool ValidBuf(TUint32 aOff)
	{
	return aOff >= 0x5000 && aOff < KIpcSize - KBufHeader && !(aOff & 3) && W(aOff + KBufItem) == aOff &&
		   W(aOff + KBufPool) < KIpcSize - KPoolRecord;
	}

// one entry into a FIFO this CPU writes; rings IRQ 94 if the CP had drained it (it rings only on empty -> non-empty)
static TBool FifoWrite(TUint32 aFifo, TUint32 aBuf)
	{
	const TUint32 w = W(aFifo + 4);
	Put(aFifo + KFifoSlots + 4 * w, aBuf);
	Put(aFifo + 4, (w + 1) & KFifoMask);					// strongly ordered mapping: the slot lands first
	Put(aFifo + 8, W(aFifo + 8) + 1);
	const TUint32 n = ((w + 1) - W(aFifo)) & KFifoMask;
	if (n > W(aFifo + 12))
		Put(aFifo + 12, n);
	if (W(aFifo) == w)
		{
		Intc(KIntcSwir) = KIrqA2CBit;
		return ETrue;
		}
	return EFalse;
	}

static void KeepLogText(TUint32 aData, TUint32 aSize)
	{
	if (LogLen > (TInt)sizeof(LogText) - 120)		// keep the newest text: drop all but the last 160 characters
		{
		const TInt keep = 160, from = LogLen - keep;
		for (TInt i = 0; i < keep; i++)
			LogText[i] = LogText[from + i];
		LogLen = keep;
		LogText[LogLen] = 0;
		}
	TInt run = 0;
	for (TUint32 i = 0; i < aSize && LogLen < (TInt)sizeof(LogText) - 2; i++)
		{
		const TUint8 c = *(const volatile TUint8*)(IpcBase + aData + i);
		if (c >= 0x20 && c < 0x7F)
			{
			LogText[LogLen++] = (char)c;
			++run;
			}
		else
			{
			if (run && run < 6)
				LogLen -= run;							// drop short runs (binary frame bytes)
			else if (run)
				LogText[LogLen++] = '|';
			run = 0;
			}
		}
	LogText[LogLen] = 0;
	}

static TBool SendRequest(const TUint32* aWords, TInt aN, TUint32& aBuf, TUint32& aDoorbell);

static TBool SendCapi2(TUint32 aMsg, TUint32 aTid, const TUint32* aBody, TInt aN, TUint32& aBuf);

// MSG_REG_GSM_IND -> ISI registration (0 none, 1 home, 2 searching, 3 limited, 5 roaming; 6 = no change)
static void NetRegUpdate(TUint32 aState, TUint32 aLac, TUint32 aCell, TUint32 aMcc, TUint32 aMnc)
	{
	switch (aState)
		{
		case 1: NetReg = 0x00; break;			// HOME
		case 5: NetReg = 0x01; break;			// ROAM
		case 2: NetReg = 0x04; break;			// NOSERV_SEARCHING
		case 6: return;							// no change
		default: NetReg = 0x03; break;			// NOSERV (none, limited)
		}
	if (aState == 1 || aState == 5)
		{
		NetLac = (TUint16)aLac;
		NetCi = aCell;
		NetRawMcc = aMcc;
		NetRawMnc = aMnc;
		NetPlmn[0] = (TUint8)(aMcc >> 8);		// MCC digits 1, 2
		NetPlmn[1] = (TUint8)aMcc;				// MNC digit 3 (F: two digits), MCC digit 3
		NetPlmn[2] = (TUint8)aMnc;				// MNC digits 1, 2
		}
	++NetRegUpdates;
	}

// The numeric operator ("262 02") when the CP has no name: MCC = nibbles n2 n3 n0 of the raw mcc, n1 = MNC digit 3
// (F: two digits), MNC digits 1/2 = low/high nibble of the raw mnc (KRIL network_handler.c; s5360/cp.py)
static void NumericName()
	{
	const TUint32 m = NetRawMcc, k = NetRawMnc;
	TInt i = 0;
	NetName[i++] = (char)('0' + ((m >> 8) & 0xF));
	NetName[i++] = (char)('0' + ((m >> 12) & 0xF));
	NetName[i++] = (char)('0' + (m & 0xF));
	NetName[i++] = ' ';
	NetName[i++] = (char)('0' + (k & 0xF));
	NetName[i++] = (char)('0' + ((k >> 4) & 0xF));
	if (((m >> 4) & 0xF) != 0xF)
		NetName[i++] = (char)('0' + ((m >> 4) & 0xF));
	NetNameLen = (TUint8)i;
	}

static void NameResponse(TUint32 aData, TUint32 aSize, TUint32 aNow)
	{
	NameRspMs = aNow;
	NameCoding = Be(aData + 4 * 15);
	TUint32 used = Be(aData + 4 * 16);
	NameType = aSize >= 4 * 33 ? Be(aData + 4 * 32) : 0;
	const TBool ucs2 = NameCoding >= 0x80 && NameCoding <= 0x82;
	if (used > 60)
		used = 60;
	TInt k = 0;
	for (TUint32 i = ucs2 ? 1 : 0; i < used && k < (TInt)sizeof(NetName); i += ucs2 ? 2 : 1)
		{
		const TUint8 c = *(const volatile TUint8*)(IpcBase + aData + 4 * 17 + i);
		if (c >= 0x20 && c < 0x7F)
			NetName[k++] = (char)c;
		}
	NetNameLen = (TUint8)k;
	if (!k)
		NumericName();
	}

// once per registered PLMN, from the 1 s timer
static void NameTick(TUint32 aNow)
	{
	if ((NetReg != 0x00 && NetReg != 0x01) || !NetRawMcc)
		return;
	const TUint32 key = (NetRawMcc << 8) | (NetRawMnc & 0xFF);
	if (key == NameAskedFor)
		return;
	NameAskedFor = key;
	NumericName();							// until the CP answers (or if it never does)
	const TUint32 body[4] = { NetRawMcc, NetRawMnc, NetLac, 0 };
	TUint32 buf;
	NameSentMs = SendCapi2(KMsgPlmnName, KNameTid, body, 4, buf) ? aNow : 0;
	}

// For the fake modem (totoro_modem.cpp HostLiveNet): EFalse until the radio is on (the fake's configured network
// stays in place); a crashed CP reports no service
TBool TotoroCpNetState(TUint8& aReg, TUint8* aPlmn, TUint16& aLac, TUint32& aCi, TUint8& aPct, TUint8& aDbm,
					   char* aName, TUint8& aNameLen)
	{
	aNameLen = (NetReg == 0x00 || NetReg == 0x01) ? NetNameLen : 0;
	for (TInt i = 0; i < aNameLen; i++)
		aName[i] = NetName[i];
	if (!CpRan || !(Steps[ERsPowerUp].iCount || (Steps[ERsState].iCount && Steps[ERsState].iW15 == 1)))
		return EFalse;
	const TBool crashed = Last.iCrash != 0;
	aReg = crashed ? 0x03 : NetReg;
	aPlmn[0] = NetPlmn[0];
	aPlmn[1] = NetPlmn[1];
	aPlmn[2] = NetPlmn[2];
	aLac = NetLac;
	aCi = NetCi;
	const TBool known = !crashed && NetRxLev <= 63;
	aPct = known ? (TUint8)(NetRxLev * 100 / 63) : 0;
	aDbm = known ? (TUint8)(110 - NetRxLev) : 0;
	return ETrue;
	}

// A SYS RPC request from the CP: {0, client index, tid, client id, msg, 1, response id, result, body...}. Every
// request is acked at once, as the CP acks ours; the ones whose response layout is known get their response
// {1, client index, tid, client id, msg + 1, 1, 0, result 0, payload}. Others are only logged: a guessed payload
// could make the CP assert.
static void ServeCpRequest(TUint32 aData, TUint32 aSize, TUint32 aNow)
	{
	++CpRequests;
	TUint32 w[12];
	for (TInt i = 0; i < 12; i++)
		w[i] = (TUint32)(4 * i + 4) <= aSize ? Be(aData + 4 * i) : 0;
	const TUint32 idx = w[1], tid = w[2], cid = w[3], msg = w[4];
	TUint32 buf, bell;
	const TUint32 ack[8] = { 2, idx, tid, cid, KMsgAck, 1, 0, 0 };
	SendRequest(ack, 8, buf, bell);

	TUint32 rsp[9] = { 1, idx, tid, cid, msg + 1, 1, 0, 0, 0 };
	TInt n = 0;										// response words; 0 = no response
	TUint32 answer = 0xFFFFFFFF;
	switch (msg)
		{
		case KReqCpps:			// {cmd, address, offset, size}: load (0) -> no file; save (1) -> accepted (not kept yet)
			answer = rsp[8] = w[8] == 1 ? KCppsPass : KCppsFileOpFail;
			n = 9;
			break;
		case KReqSimLock:		// CAPI2: response via CAPI2_SerializeRsp: CAPI2 header and ClientInfo zero, then
			{					// SIMLOCK_STATE_t, five SIM_SECURITY_STATE_t, all 0 = SIM_SECURITY_OPEN
			const TUint32 lock[20] = { 1, idx, tid, cid, KRspSimLock, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
			SendRequest(lock, 20, buf, bell);
			++CpReqAnswered;
			answer = 0;
			}
			break;
		case KReqPedestal:		// {enable}: Linux answers TRUE
			answer = rsp[8] = 1;
			n = 9;
			break;
		case KReqSimReady:		// {simldo}: Boolean
			answer = rsp[8] = TotoroPmuSimLdoOn() ? 1 : 0;
			n = 9;
			break;
		case KReqActivateSim:	// {simldo, volt}: no payload in the response
			answer = TotoroPmuSimLdo((TInt)w[9]) ? 1 : 0;
			n = 8;
			break;
		default:
			++CpReqUnknown;
			break;
		}
	if (n)
		{
		SendRequest(rsp, n, buf, bell);
		++CpReqAnswered;
		}
	SCpReq& r = CpReqLog[(CpRequests - 1) % KCpReqKeep];
	r.iMs = aNow;
	r.iMsg = msg;
	r.iTid = tid;
	r.iB0 = w[8];
	r.iB1 = w[9];
	r.iB2 = w[10];
	r.iB3 = w[11];
	r.iAnswer = answer;
	}

static void UssdHandleRsp(TUint32 aMsg, TUint32 aData, TUint32 aSize);

// what the CP sent us: decode, then hand every CP buffer straight back (free FIFO 0x1048)
static void DrainToAp(TUint32 aNow)
	{
	for (TInt guard = 0; guard < 64 && W(KFifoToAp) != W(KFifoToAp + 4); guard++)
		{
		const TUint32 r = W(KFifoToAp);
		const TUint32 buf = W(KFifoToAp + KFifoSlots + 4 * r);
		Put(KFifoToAp, (r + 1) & KFifoMask);
		++RxCount;
		if (!ValidBuf(buf))
			{
			++RxBad;
			continue;									// not a buffer: never free it
			}
		const TUint32 pool = W(buf + KBufPool), dst = W(pool + KPoolDst);
		const TUint32 data = W(buf + KBufDataOff), size = W(buf + KBufDataSize);
		const TBool dataOk = data < KIpcSize && size <= 0x2000 && data + size <= KIpcSize;
		if (dst == KEpCapi2App && dataOk)
			{
			++RxRpc;
			SRx& x = RxLog6[(RxRpc - 1) % KRxKeep];
			x.iMs = aNow;
			x.iBuf = buf;
			x.iDst = dst;
			x.iSize = size;
			for (TInt i = 0; i < 12; i++)
				x.iW[i] = (TUint32)(4 * i + 4) <= size ? Be(data + 4 * i) : 0;
			if (x.iW[2] == KPingTid && x.iW[4] == KMsgAck && !RxAckMs)
				RxAckMs = aNow;
			if (x.iW[2] == KPingTid && x.iW[4] == KMsgAdcRsp && !RxRspMs)
				{
				RxRspMs = aNow;
				AdcResult = x.iW[7];
				AdcValue = x.iW[10];
				}
			if (x.iW[0] == 0)
				ServeCpRequest(data, size, aNow);		// the CP asking us something
			// radio step response: tid and response id match the request in flight
			if (RadioWaiting && x.iW[0] == 1 && x.iW[2] == RadioTid && RadioStep >= 0 && RadioStep < ERsSteps &&
				x.iW[4] == KRadioMsg[RadioStep] + 1)
				{
				SStep& st = Steps[RadioStep];
				st.iRspMs = aNow;
				st.iResult = Be(data + 4 * 9);
				st.iW15 = size >= 64 ? Be(data + 4 * 15) : 0xFFFFFFFF;
				st.iW16 = size >= 68 ? Be(data + 4 * 16) : 0xFFFFFFFF;
				++st.iCount;
				RadioWaiting = EFalse;
				if (RadioStep == ERsRxLevel && st.iW15 <= 63)
					NetRxLev = st.iW15;					// SYS_GET_RX_LEVEL: w15 RXLEV (0xFF: keep the last level)
				}
			// unsolicited indications
			if (x.iW[0] == 1 && x.iW[2] == 0 && x.iW[3] == 0)
				{
				TUint32* keep = NULL;
				TInt keepN = 0;
				switch (x.iW[4])
					{
					case KIndRssi:		// w15 present, w16 RXLEV, w17 quality
						++IndRssi; keep = RssiW; keepN = 20;
						if (size >= 68 && Be(data + 4 * 16) <= 63)	// 0xFF (not measured now): keep the last level
							{
							NetRxLev = Be(data + 4 * 16);
							++NetRssiUpdates;
							}
						break;
					case KIndRegGsm:	// w16 state, w18 LAC, w19 cell, w20/w21 raw MCC/MNC (3GPP BCD already)
						++IndRegGsm; keep = RegGsmW; keepN = 28;
						if (size >= 88)
							NetRegUpdate(Be(data + 4 * 16), Be(data + 4 * 18), Be(data + 4 * 19), Be(data + 4 * 20),
										 Be(data + 4 * 21));
						break;
					case KIndRegGprs: ++IndRegGprs; break;
					case KIndNetName: ++IndName; break;
					case KIndSimDet: ++IndSimDet; keep = SimDetW; keepN = 20; break;
					default: ++IndOther; IndLastOther = x.iW[4]; break;
					}
				for (TInt i = 0; keep && i < keepN; i++)
					keep[i] = (TUint32)(4 * i + 4) <= size ? Be(data + 4 * i) : 0;
				}
			// MSG_MS_PLMN_NAME_RSP: w15 long name coding (0 GSM alphabet, 0x80..0x82 UCS-2), w16 bytes used,
			// w17.. 60 bytes, w32 name type (0 invalid .. 4 table); short name w34.., w53 found
			if (x.iW[0] == 1 && x.iW[2] == KNameTid && x.iW[4] == KMsgPlmnName + 1 && size >= 4 * 33)
				NameResponse(data, size, aNow);
			if (x.iW[0] == 1 && (x.iW[4] == KMsgUssdDataInd || x.iW[4] == KMsgUssdDataRsp ||
				x.iW[4] == KMsgUssdEndInd || x.iW[4] == KMsgUssdCallIdxInd))
				UssdHandleRsp(x.iW[4], data, size);
			if (x.iW[2] == KSwTid && x.iW[4] == KMsgAck && !SwAckMs)
				SwAckMs = aNow;
			if (x.iW[2] == KSwTid && x.iW[4] == KMsgSwVerRsp && !SwRspMs)
				{
				SwRspMs = aNow;
				SwSize = size;
				for (TInt i = 0; i < 24; i++)
					SwW[i] = (TUint32)(4 * i + 4) <= size ? Be(data + 4 * i) : 0;
				TInt k = 0;
				for (TUint32 i = 0; i < size && k < (TInt)sizeof(SwText) - 1; i++)
					{
					const TUint8 c = *(const volatile TUint8*)(IpcBase + data + i);
					if (c >= 0x20 && c < 0x7F)
						SwText[k++] = (char)c;
					}
				SwText[k] = 0;
				}
			}
		else if (dst == KEpLogApps && dataOk)
			{
			++RxLog;
			KeepLogText(data, size);
			}
		else
			++RxOther;
		Put(buf + KBufStatus, KBufFree);
		FifoWrite(KFifoCpFree, buf);
		}
	}

// our buffers the CP is done with (free FIFO 0x3068): the SM free list is left as Linux left it (the CP never uses
// AP pool queues); the ping buffer simply becomes free again
static void DrainApFree(TUint32 aNow)
	{
	for (TInt guard = 0; guard < 64 && W(KFifoApFree) != W(KFifoApFree + 4); guard++)
		{
		const TUint32 r = W(KFifoApFree);
		const TUint32 buf = W(KFifoApFree + KFifoSlots + 4 * r);
		Put(KFifoApFree, (r + 1) & KFifoMask);
		++ApReturned;
		if (buf == PingBuf && !PingReturnedMs)
			PingReturnedMs = aNow;
		}
	}

static TBool SendRequest(const TUint32* aWords, TInt aN, TUint32& aBuf, TUint32& aDoorbell);

// checks, then adopt Linux's AP CAPI2 pool and send MSG_HAL_ADC_CTRL_REQ (channel 1)
static TInt Ping(TUint32 aNow)
	{
	if (W(KOffSize) != KIpcSize) return -1;
	if (W(KOffInitCp) != KSmConfigured || W(KOffInitAp) != KSmConfigured) return -2;
	if (W(KOffCrash) != 0) return -3;
	if (W(KOffPsApAccess) != 0) return -4;
	if (W(KOffEndpoints + 16 * KEpCapi2Cp) != KCpuCp || W(KOffEndpoints + 16 * KEpCapi2App) != KCpuAp) return -5;
	if (W(KOffProps + 4 * KPropCpRpcReady) != 1) return -6;
	for (TUint32 f = KFifoToCp; f <= KFifoApFree; f += 0x1010)
		if (W(f) != W(f + 4)) return -7;				// everything drained: a quiet link
	TUint32 pool = W(KOffFirstPool);
	for (TInt n = 0; n < 26 && pool; n++)
		{
		if (pool >= KIpcSize - KPoolRecord || (pool & 3)) return -8;
		if (W(pool + KPoolCpu) == KCpuAp && W(pool + KPoolSrc) == KEpCapi2App && W(pool + KPoolDst) == KEpCapi2Cp &&
			W(pool + KPoolMaxData) == 0x800 && W(pool + KPoolMaxHdr) == 4 && W(pool + KPoolMaxBufs) == 32 &&
			W(pool + KPoolFreeQItem) == pool)
			break;
		pool = W(pool + KPoolNext);
		}
	if (!pool) return -9;
	PingPool = pool;

	// request: SYS RPC, 18 XDR words
	static const TUint32 KReq[18] = {
		0, 2, KPingTid, 0,				// REQUEST, client index 2, tid, client id 0
		KMsgAdcReq, 1, KMsgAdcRsp, 0,	// msg id, payload present, SYS pre-header: response id, result
		0, 1, 1, 1,						// action GET, request present, channel 1, value pointer present
		0, 0, 0, 0,						// value, callback result, context, read count
		0, 1 };							// trigger not aligned, delay 1
	PingMs = aNow;
	return SendRequest(KReq, 18, PingBuf, PingDoorbell) ? 1 : -10;
	}

// one RPC message in a free buffer of the adopted AP pool: 4-byte RPC/IPC header (channel 0), then aN XDR words
static TBool SendRequest(const TUint32* aWords, TInt aN, TUint32& aBuf, TUint32& aDoorbell)
	{
	const TUint32 stride = KBufHeader + 4 + 0x800;
	TUint32 buf = 0;
	for (TUint32 i = 0; i < 32 && !buf; i++)
		{
		const TUint32 b = PingPool + KPoolRecord + i * stride;
		if (W(b + KBufItem) == b && W(b + KBufPool) == PingPool && W(b + KBufStart) == b + KBufHeader &&
			W(b + KBufStatus) == KBufFree)
			buf = b;
		}
	if (!buf)
		return EFalse;
	const TUint32 data = buf + KBufHeader + 4;
	Put(buf + KBufHeader, 0);
	for (TInt i = 0; i < aN; i++)
		PutBe(data + 4 * i, aWords[i]);
	Put(buf + KBufDataOff, data);
	Put(buf + KBufDataSize, 4 * aN);
	Put(buf + KBufHdrSize, 4);
	Put(buf + KBufUser, 0);
	Put(buf + KBufStatus, KBufSent);
	aBuf = buf;
	aDoorbell = FifoWrite(KFifoToCp, buf);
	return ETrue;
	}

// a CAPI2 request: RPC header, CAPI2 header {client, msg, response msg, result}, ClientInfo {client,
// ref = tid, dialog 0x80000000 | n, SIM 0, reserved = tid}, then the message's own XDR body (aN words, may be 0)
static TBool SendCapi2Ex(TUint32 aMsg, TUint32 aRespId, TUint32 aTid, const TUint32* aBody, TInt aN, TUint32& aBuf)
	{
	TUint32 req[15 + 48] = {
		0, 1, aTid, KCapi2Client, aMsg, 1,
		KCapi2Client, aMsg, aRespId, 0,
		KCapi2Client, aTid, 0x80000000u | Dialog++, 0, aTid };
	if (aN > 48)
		return EFalse;
	for (TInt i = 0; i < aN; i++)
		req[15 + i] = aBody[i];
	TUint32 bell = 0;
	return SendRequest(req, 15 + aN, aBuf, bell);
	}

static TBool SendCapi2(TUint32 aMsg, TUint32 aTid, const TUint32* aBody, TInt aN, TUint32& aBuf)
	{
	return SendCapi2Ex(aMsg, aMsg + 1, aTid, aBody, aN, aBuf);
	}

// ---- USSD (PN_SS 06 04/05/06 <-> Broadcom CAPI2 SS)

static TInt UssdUnpack7(const TUint8* aIn, TInt aInLen, TUint8* aOut, TInt aMaxOut)
	{
	TInt n = (aInLen * 8) / 7;
	if (n > aMaxOut)
		n = aMaxOut;
	for (TInt i = 0; i < n; i++)
		{
		const TInt bit = i * 7, b = bit >> 3, sh = bit & 7;
		TUint8 v = (TUint8)((aIn[b] >> sh) & 0x7F);
		if (sh > 1 && b + 1 < aInLen)
			v |= (TUint8)((aIn[b + 1] << (8 - sh)) & 0x7F);
		if (v == 0x00)
			v = '@';
		else if (v == 0x11)
			v = '_';
		aOut[i] = v;
		}
	if (n > 0 && (n & 7) == 0 && (aOut[n - 1] == 0x0D || aOut[n - 1] == '@'))
		--n;
	return n;
	}

static TInt UssdPack7(const TUint8* aIn, TInt aInLen, TUint8* aOut, TInt aMaxOut)
	{
	if (aInLen <= 0)
		return 0;
	TInt outLen = (aInLen * 7 + 7) / 8;
	if (outLen > aMaxOut)
		{
		outLen = aMaxOut;
		aInLen = (outLen * 8) / 7;
		}
	for (TInt i = 0; i < outLen; i++)
		aOut[i] = 0;
	for (TInt i = 0; i < aInLen; i++)
		{
		TUint8 v = aIn[i] & 0x7F;
		if (v == '@')
			v = 0x00;
		else if (v == '_')
			v = 0x11;
		const TInt bit = i * 7, b = bit >> 3, sh = bit & 7;
		aOut[b] |= (TUint8)(v << sh);
		if (sh > 1 && b + 1 < outLen)
			aOut[b + 1] |= (TUint8)(v >> (8 - sh));
		}
	if ((aInLen & 7) == 7 && outLen > 0)
		aOut[outLen - 1] |= (TUint8)(0x0D << 1);		// 3GPP 23.038 7-bit <CR> padding
	return outLen;
	}

void TotoroCpUssdSend(TUint8 aDcs, TUint8 aType, const TUint8* aData, TInt aLen)
	{
	UssdTxType = aType;
	TInt n = 0;
	if (aType != 5 && aData && aLen > 0)
		{
		if (aDcs == 0x0F || (aDcs & 0xF0) == 0x00)
			n = UssdUnpack7(aData, aLen, UssdTxStr, 160);
		else
			{
			n = aLen > 160 ? 160 : aLen;
			for (TInt i = 0; i < n; i++)
				UssdTxStr[i] = aData[i];
			}
		}
	UssdTxStr[n] = 0;
	UssdTxLen = (TUint8)n;
	UssdTxPending = ETrue;
	}

TBool TotoroCpUssdTake(TUint8& aDcs, TUint8& aType, TUint8* aData, TUint8& aLen)
	{
	if (!UssdRxReady)
		return EFalse;
	aDcs = UssdRxDcs;
	aType = UssdRxType;
	aLen = UssdRxLen;
	for (TInt i = 0; i < aLen; i++)
		aData[i] = UssdRxBuf[i];
	UssdRxReady = EFalse;
	return ETrue;
	}

static void UssdTick()
	{
	if (!UssdTxPending)
		return;
	UssdTxPending = EFalse;
	++UssdTxCount;
	TUint32 buf = 0;
	const TUint32 tid = UssdTid++;
	if (UssdTxType == 5)
		{
		if (UssdCallIndex != 0xFF)
			{
			const TUint32 body[1] = { UssdCallIndex };
			SendCapi2Ex(KMsgUssdEnd, KMsgUssdEndRsp, tid, body, 1, buf);
			UssdCallIndex = 0xFF;
			}
		return;
		}
	if (UssdCallIndex == 0xFF)
		{
		// MSG_SS_SENDUSSDCONNECTREQ_REQ: xdr_pointer(1), used_size, xdr_opaque(161 -> 41 words), dcs
		TUint32 body[44];
		for (TInt i = 0; i < 44; i++)
			body[i] = 0;
		body[0] = 1;
		body[1] = UssdTxLen;
		for (TInt i = 0; i < UssdTxLen && i < 161; i++)
			body[2 + (i >> 2)] |= (TUint32)UssdTxStr[i] << (24 - 8 * (i & 3));
		body[43] = 0x0F;
		SendCapi2Ex(KMsgUssdConnect, KMsgUssdDataRsp, tid, body, 44, buf);
		}
	else
		{
		// MSG_SS_SENDUSSDDATA_REQ: ussd_id, dcs, dlen, xdr_bytes(dlen + 1)
		TUint32 body[4 + 41];
		const TInt blen = UssdTxLen + 1;
		const TInt words = (blen + 3) >> 2;
		for (TInt i = 0; i < 4 + words; i++)
			body[i] = 0;
		body[0] = UssdCallIndex;
		body[1] = 0x0F;
		body[2] = UssdTxLen;
		body[3] = (TUint32)blen;
		for (TInt i = 0; i < UssdTxLen && i < 160; i++)
			body[4 + (i >> 2)] |= (TUint32)UssdTxStr[i] << (24 - 8 * (i & 3));
		SendCapi2Ex(KMsgUssdData, KMsgUssdDataRsp, tid, body, 4 + words, buf);
		}
	}

static void UssdHandleRsp(TUint32 aMsg, TUint32 aData, TUint32 aSize)
	{
	if (aMsg == KMsgUssdCallIdxInd)
		{
		if (aSize >= 68 && Be(aData + 4 * 15) == 1)
			UssdCallIndex = (TUint8)Be(aData + 4 * 16);
		return;
		}
	if (aMsg == KMsgUssdEndInd)
		{
		UssdCallIndex = 0xFF;
		return;
		}
	// MSG_USSD_DATA_IND (0x0B00) / MSG_USSD_DATA_RSP (0x0B01): pointer w15, call_index w16,
	// service_type w17, err_code w22, code_type w23, dcs w24, used_size w25, string @ w26
	if (aSize < 4 * 26 || Be(aData + 4 * 15) != 1)
		return;
	++UssdRxCount;
	const TUint32 idx = Be(aData + 4 * 16);
	const TUint32 svc = Be(aData + 4 * 17);
	const TUint32 err = Be(aData + 4 * 22);
	const TUint32 ctype = Be(aData + 4 * 23);
	const TUint32 ulen = Be(aData + 4 * 25);
	UssdLastSvc = svc;
	UssdLastErr = err;
	if (svc == 0 || svc == 9)			// USSD_REQUEST / USSD_REGISTRATION (interactive)
		{
		UssdCallIndex = (TUint8)idx;
		UssdRxType = 2;					// SS_GSM_USSD_COMMAND (Reply + Cancel)
		}
	else if (svc == 1 || svc == 2 || svc == 5)	// NOTIFICATION / RETURN_RESULT
		{
		if (svc == 5)
			UssdCallIndex = 0xFF;
		UssdRxType = 3;					// SS_GSM_USSD_NOTIFY (OK dialog)
		}
	else
		{
		UssdCallIndex = 0xFF;
		UssdRxType = 5;					// SS_GSM_USSD_END (release)
		}
	TInt n = (TInt)ulen;
	if (n < 0) n = 0;
	if (n > 160) n = 160;
	if ((TUint32)(4 * 26 + n) > aSize)
		n = aSize > 4 * 26 ? (TInt)(aSize - 4 * 26) : 0;
	TUint8 raw[160];
	for (TInt i = 0; i < n; i++)
		raw[i] = *(volatile const TUint8*)(IpcBase + aData + 4 * 26 + i);
	if (ctype == 0x80 || ctype == 0xF0)		// UCS-2
		{
		UssdRxDcs = 0x48;
		UssdRxLen = (TUint8)n;
		for (TInt i = 0; i < n; i++)
			UssdRxBuf[i] = raw[i];
		}
	else
		{
		UssdRxDcs = 0x0F;
		UssdRxLen = (TUint8)UssdPack7(raw, n, UssdRxBuf, 160);
		}
	UssdRxReady = ETrue;
	}

static TBool SendCapi2Empty(TUint32 aMsg, TUint32 aTid, TUint32& aBuf)
	{
	return SendCapi2(aMsg, aTid, NULL, 0, aBuf);
	}

// CAPI2 MSG_SYSPARAM_GET_SW_VERSION_REQ (no payload; dialog 1)
static TInt SendSwVersion(TUint32 aNow)
	{
	SwMs = aNow;
	return SendCapi2Empty(KMsgSwVerReq, KSwTid, SwBuf) ? 1 : -1;
	}

// the radio step, once a second after the SW version answer: system state; power up without RF if off; SIM present;
// PIN status; full power up only if the PIN status is "ready" (0); then the RX level every 10 s. One request in
// flight; 10 s without its response stops the sequence (iResult 0xDEAD).
static void RadioStart(TInt aStep, TUint32 aNow)
	{
	RadioStep = aStep;
	if (aStep >= ERsSteps)
		return;
	RadioTid = 0x110 + aStep + 0x10 * (Steps[aStep].iCount & 0xF);
	TUint32 buf = 0;
	Steps[aStep].iSentMs = aNow;
	RadioWaiting = SendCapi2Empty(KRadioMsg[aStep], RadioTid, buf);
	RadioWaitMs = aNow;
	if (!RadioWaiting)
		{
		Steps[aStep].iResult = 0xBEEF;			// no free buffer
		RadioStep = ERsSteps;
		}
	}

static void RadioTick(TUint32 aNow)
	{
	if (!RadioOn || !SwRspMs || RadioStep >= ERsSteps)
		return;
	if (RadioStep < 0)
		{
		RadioStart(ERsState, aNow);
		return;
		}
	if (RadioWaiting)
		{
		if (aNow - RadioWaitMs > 30000)		// power-up waits on the CP's own requests to us
			{
			Steps[RadioStep].iResult = 0xDEAD;
			RadioStep = ERsSteps;
			}
		return;
		}
	if (NextRxMs && (TInt)(aNow - NextRxMs) < 0)
		return;									// a pause before the next step
	NextRxMs = 0;
	const SStep& st = Steps[RadioStep];
	switch (RadioStep)
		{
		case ERsState:			// 0 off, 1 on, 2 on without RF
			RadioStart(st.iW15 == 0 ? ERsNoRf : ERsSimPresent, aNow);
			break;
		case ERsNoRf:
			if (!st.iCount || aNow - st.iRspMs < 3000)
				{
				NextRxMs = st.iRspMs + 3000;	// give the SIM a moment to be detected
				break;
				}
			RadioStart(ERsSimPresent, aNow);
			break;
		case ERsSimPresent:
			RadioStart(ERsPin, aNow);
			break;
		case ERsPin:			// 0 ready: power up (unless the stack is already fully on); anything else: stop here
			if (st.iW15 != 0)
				RadioStep = ERsSteps;
			else if (Steps[ERsState].iW15 == 1)
				RadioStart(ERsRxLevel, aNow);
			else
				RadioStart(ERsPowerUp, aNow);
			break;
		case ERsPowerUp:
			NextRxMs = aNow + 10000;
			RadioStep = ERsRxLevel;
			Steps[ERsRxLevel].iCount = 0;
			RadioWaiting = EFalse;
			break;
		case ERsRxLevel:
			if (st.iCount && aNow - st.iRspMs < 10000)
				break;
			RadioStart(ERsRxLevel, aNow);
			break;
		}
	}

static void Take(SCpSnap& aS)
	{
	aS.iInitCp = W(KOffInitCp);
	aS.iInitAp = W(KOffInitAp);
	aS.iCrash = W(KOffCrash);
	aS.iCrashDump = W(KOffCrashDump);
	aS.iAllocCp = W(KOffAllocCp);
	aS.iAllocAp = W(KOffAllocAp);
	aS.iBufsCp = W(KOffBufsCp);
	aS.iBufsAp = W(KOffBufsAp);
	for (TInt f = 0; f < 4; f++)
		for (TInt k = 0; k < 4; k++)
			aS.iFifo[f][k] = W(KFifoToCp + f * 0x1010 + k * 4);
	aS.iIsr2 = Intc(KIntcIsr);
	aS.iMs = NowMs();
	}

static const char* InitName(TUint32 aV)
	{
	return aV == KSmConfigured ? "configured" : aV == KSmInitialised ? "initialised" : aV == 0 ? "zero" : "?";
	}

static void CpTimerFn(TAny*)		// timer IDFC: uncached memory and INTC accesses only
	{
	SCpSnap s;
	Take(s);
	++Samples;
	if (s.iFifo[2][2] != Last.iFifo[2][2])		// CP -> AP WriteCount: the CP sent something
		{
		++CpSendMoves;
		if (!FirstSendMs)
			FirstSendMs = s.iMs;
		LastSendMs = s.iMs;
		}
	if (s.iCrash != Last.iCrash)
		++CrashChanges;
	if (s.iInitCp != Last.iInitCp || s.iInitAp != Last.iInitAp)
		++InitChanges;
	if ((s.iIsr2 & KIrqC2ABit) && !Irq95FirstMs)
		Irq95FirstMs = s.iMs ? s.iMs : 1;
	if (PingAt >= 0 && (TInt)Samples >= PingAt && !PingErr)
		PingErr = Ping(s.iMs);
	if (PingErr == 1 && s.iCrash == 0)
		{
		if (!PingConsumedMs && W(KFifoToCp) == W(KFifoToCp + 4))
			PingConsumedMs = s.iMs;
		Intc(KIntcSicr) = KIrqC2ABit;			// clear the CP's doorbell, then drain (it rings only when empty)
		DrainToAp(s.iMs);
		DrainApFree(s.iMs);
		// the CAPI2 step, only after the SYS request worked
		if (!SwErr && Capi2On && RxRspMs && AdcResult == 0 && s.iMs - RxRspMs >= 5000)
			SwErr = SendSwVersion(s.iMs);
		else if (SwRspMs && s.iMs - SwRspMs >= 3000)
			{
			RadioTick(s.iMs);
			NameTick(s.iMs);
			UssdTick();
			}
		}
	Last = s;
	CpTimer->OneShot(NKern::TimerTicks(1000));
	}

void TotoroCpInit()
	{
	if (!BoardConfigIntValue("cp.probe", 1))
		return;
	if (DPlatChunkHw::New(IpcChunk, KIpcPhys, KIpcSize, EMapAttrSupRw | EMapAttrFullyBlocking) != KErrNone ||
		DPlatChunkHw::New(CpChunk, KCpImagePhys, 0x1000, EMapAttrSupRo | EMapAttrFullyBlocking) != KErrNone)
		{
		Kern::Printf("totoro CP: map failed");
		return;
		}
	IpcBase = IpcChunk->LinearAddress();
	Ipc = (volatile TUint32*)IpcBase;
	CpMarker = ((volatile const TUint32*)CpChunk->LinearAddress())[KCpMarkerOff >> 2];
	if (DPlatChunkHw::New(DumpChunk, KCpDumpPage, 0x1000, EMapAttrSupRo | EMapAttrFullyBlocking) == KErrNone)
		DumpPage = (volatile const TUint32*)DumpChunk->LinearAddress();
	Take(Boot);
	Last = Boot;
	CpRan = ETrue;
	if (BoardConfigIntValue("cp.ping", 1) && CpMarker == KCpMarker)
		PingAt = BoardConfigIntValue("cp.ping_s", 20);
	Capi2On = BoardConfigIntValue("cp.capi2", 1) != 0;
	RadioOn = Capi2On && BoardConfigIntValue("cp.radio", 1) != 0;
	Kern::Printf("totoro CP: image marker %08x (%s); IPC CP %s AP %s, crash %d, CP->AP r/w/count %x/%x/%x; ping at %d s",
				 CpMarker, CpMarker == KCpMarker ? "present" : "MISSING", InitName(Boot.iInitCp), InitName(Boot.iInitAp),
				 Boot.iCrash, Boot.iFifo[2][0], Boot.iFifo[2][1], Boot.iFifo[2][2], PingAt);
	CpTimer = new NTimer(CpTimerFn, NULL);
	if (CpTimer)
		CpTimer->OneShot(NKern::TimerTicks(1000));
	}

static void SnapLines(const char* aTag, const SCpSnap& aS)
	{
	Kern::Printf("CP R: %s at %d ms: init CP %08x AP %08x, crash %d dump %08x, alloc %x/%x, bufs %x/%x, IRQ95 raw %d",
				 aTag, aS.iMs, aS.iInitCp, aS.iInitAp, aS.iCrash, aS.iCrashDump, aS.iAllocCp, aS.iAllocAp, aS.iBufsCp,
				 aS.iBufsAp, (aS.iIsr2 & KIrqC2ABit) ? 1 : 0);
	Kern::Printf("CP R: %s fifos r/w/count/hwm: AP->CP %x/%x/%x/%x, CP buf ret %x/%x/%x/%x, CP->AP %x/%x/%x/%x, AP buf ret %x/%x/%x/%x",
				 aTag, aS.iFifo[0][0], aS.iFifo[0][1], aS.iFifo[0][2], aS.iFifo[0][3], aS.iFifo[1][0], aS.iFifo[1][1],
				 aS.iFifo[1][2], aS.iFifo[1][3], aS.iFifo[2][0], aS.iFifo[2][1], aS.iFifo[2][2], aS.iFifo[2][3],
				 aS.iFifo[3][0], aS.iFifo[3][1], aS.iFifo[3][2], aS.iFifo[3][3]);
	}

void TotoroCpReport()
	{
	if (!CpRan)
		{
		Kern::Printf("CP R: probe off (cp.probe=0) or map failed");
		return;
		}
	Kern::Printf("CP R: image marker %08x (%s); %d samples; CP sent on %d of them (first %d ms, last %d ms); crash changes %d, handshake changes %d; IRQ95 first raised %d ms",
				 CpMarker, CpMarker == KCpMarker ? "present" : "MISSING", Samples, CpSendMoves, FirstSendMs, LastSendMs,
				 CrashChanges, InitChanges, Irq95FirstMs);
	SnapLines("boot", Boot);
	SnapLines("last", Last);
	// the CP's crash summary, when CrashDump points into the page mapped at boot
	const TUint32 dump = Last.iCrashDump;
	if (Last.iCrash && DumpPage && (dump & ~0xFFFu) == KCpDumpPage)
		{
		const TUint32 o = (dump & 0xFFF) >> 2;
		TUint32 d[16];
		for (TInt i = 0; i < 16; i++)
			d[i] = o + i < 0x400 ? DumpPage[o + i] : 0;
		Kern::Printf("CP R: crash dump %08x: %08x %08x %08x %08x %08x %08x %08x %08x", dump, d[0], d[1], d[2], d[3],
					 d[4], d[5], d[6], d[7]);
		Kern::Printf("CP R: crash dump +32: %08x %08x %08x %08x %08x %08x %08x %08x", d[8], d[9], d[10], d[11], d[12],
					 d[13], d[14], d[15]);
		char t[121];
		TInt k = 0;
		const volatile TUint8* b = (const volatile TUint8*)DumpPage;
		for (TUint32 i = dump & 0xFFF; i < 0x1000 && k < 120; i++)
			if (b[i] >= 0x20 && b[i] < 0x7F)
				t[k++] = (char)b[i];
		t[k] = 0;
		Kern::Printf("CP R: crash dump text: %s", t);
		}
	Kern::Printf("CP R: ping %d (1 sent; <0 refused) at %d ms, pool %x buf %x doorbell %d; consumed %d ms, buffer back %d ms",
				 PingErr, PingMs, PingPool, PingBuf, PingDoorbell, PingConsumedMs, PingReturnedMs);
	Kern::Printf("CP R: rx %d (rpc %d log %d other %d bad %d), AP bufs back %d; ack %d ms, response %d ms: result %d ADC %d (0x%x)",
				 RxCount, RxRpc, RxLog, RxOther, RxBad, ApReturned, RxAckMs, RxRspMs, AdcResult, AdcValue, AdcValue);
	const TUint32 n = RxRpc < (TUint32)KRxKeep ? RxRpc : (TUint32)KRxKeep;
	for (TUint32 i = 0; i < n; i++)
		{
		const SRx& x = RxLog6[(RxRpc - n + i) % KRxKeep];
		Kern::Printf("CP R: rpc %d ms buf %x size %d: %x %x %x %x %x %x %x %x %x %x %x %x", x.iMs, x.iBuf, x.iSize,
					 x.iW[0], x.iW[1], x.iW[2], x.iW[3], x.iW[4], x.iW[5], x.iW[6], x.iW[7], x.iW[8], x.iW[9], x.iW[10],
					 x.iW[11]);
		}
	Kern::Printf("CP R: capi2 sw version %d (1 sent) at %d ms buf %x: ack %d ms, response %d ms, %d bytes",
				 SwErr, SwMs, SwBuf, SwAckMs, SwRspMs, SwSize);
	if (SwRspMs)
		{
		for (TInt i = 0; i < 24; i += 12)
			Kern::Printf("CP R: sw rsp +%d: %x %x %x %x %x %x %x %x %x %x %x %x", 4 * i, SwW[i], SwW[i + 1], SwW[i + 2],
						 SwW[i + 3], SwW[i + 4], SwW[i + 5], SwW[i + 6], SwW[i + 7], SwW[i + 8], SwW[i + 9], SwW[i + 10],
						 SwW[i + 11]);
		Kern::Printf("CP R: sw rsp text: %s", SwText);
		}
	static const char* const KStepName[ERsSteps] = { "state", "power no-RF", "SIM present", "PIN status", "power up",
													  "RX level" };
	Kern::Printf("CP R: radio %s, step %d%s", RadioOn ? "on" : "off (cp.radio=0)", RadioStep,
				 RadioWaiting ? " (waiting)" : "");
	for (TInt i = 0; i < ERsSteps; i++)
		if (Steps[i].iSentMs)
			Kern::Printf("CP R: radio %s: sent %d ms, response %d ms (x%d): result %x, w15 %x w16 %x", KStepName[i],
						 Steps[i].iSentMs, Steps[i].iRspMs, Steps[i].iCount, Steps[i].iResult, Steps[i].iW15,
						 Steps[i].iW16);
	Kern::Printf("CP R: indications: RSSI %d, reg GSM %d, reg GPRS %d, network name %d, SIM detect %d, other %d (last %x)",
				 IndRssi, IndRegGsm, IndRegGprs, IndName, IndSimDet, IndOther, IndLastOther);
	{
	char nm[17];
	TInt i = 0;
	for (; i < NetNameLen && i < 16; i++)
		nm[i] = NetName[i];
	nm[i] = 0;
	Kern::Printf("CP R: live net: reg %02x RXLEV %d, operator \"%s\" (name asked %d ms, answered %d ms, coding %x type %d)",
				 NetReg, NetRxLev, nm, NameSentMs, NameRspMs, NameCoding, NameType);
	if (UssdTxCount || UssdRxCount)
		Kern::Printf("CP R: ussd tx %d rx %d idx %x svc %x err %x", UssdTxCount, UssdRxCount, UssdCallIndex, UssdLastSvc,
					 UssdLastErr);
	}
	{
	TInt op, ldo, lastVolt, lastOk;
	TotoroPmuSimReport(op, ldo, lastVolt, lastOk);
	Kern::Printf("CP R: CP requests %d (answered %d, unknown %d); SIM LDO op %02x ctrl %02x, last activate volt %d ok %d",
				 CpRequests, CpReqAnswered, CpReqUnknown, op, ldo, lastVolt, lastOk);
	}
	const TUint32 nr = CpRequests < (TUint32)KCpReqKeep ? CpRequests : (TUint32)KCpReqKeep;
	for (TUint32 i = 0; i < nr; i++)
		{
		const SCpReq& r = CpReqLog[(CpRequests - nr + i) % KCpReqKeep];
		Kern::Printf("CP R: cp req %d ms msg %x tid %x body %x %x %x %x -> %x", r.iMs, r.iMsg, r.iTid, r.iB0, r.iB1,
					 r.iB2, r.iB3, r.iAnswer);
		}
	if (IndRegGsm)
		Kern::Printf("CP R: last reg GSM w15..: %x %x %x %x %x %x %x %x %x %x %x %x %x", RegGsmW[15], RegGsmW[16],
					 RegGsmW[17], RegGsmW[18], RegGsmW[19], RegGsmW[20], RegGsmW[21], RegGsmW[22], RegGsmW[23],
					 RegGsmW[24], RegGsmW[25], RegGsmW[26], RegGsmW[27]);
	if (IndRssi)
		Kern::Printf("CP R: last RSSI w0..: %x %x %x %x %x | w15..: %x %x %x %x %x", RssiW[0], RssiW[1], RssiW[2],
					 RssiW[3], RssiW[4], RssiW[15], RssiW[16], RssiW[17], RssiW[18], RssiW[19]);
	if (IndSimDet)
		Kern::Printf("CP R: last SIM detect w15..: %x %x %x %x %x", SimDetW[15], SimDetW[16], SimDetW[17], SimDetW[18],
					 SimDetW[19]);
	for (TInt o = 0; o < LogLen; o += 120)		// Kern::Printf drops long lines: 120 characters each
		{
		char part[121];
		TInt k = 0;
		for (; k < 120 && o + k < LogLen; k++)
			part[k] = LogText[o + k];
		part[k] = 0;
		Kern::Printf("CP R: cp log +%d: %s", o, part);
		}
	}
