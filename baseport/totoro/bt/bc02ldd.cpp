// totoro (Samsung GT-S5360, symbian-s5360): BC02.LDD stand-in for the Nokia 5800's Hci.dll.
// Original code (MIT). Interface facts: docs/drivers/bt-bc02-interface.md (from disassembly of the 5800's
// own Hci.dll / BC02.LDD; no Nokia code here).
//
// Hci.dll opens "BC02" (TVersion 1.0.541, no PDD name, unit = flags) and uses it like a DComm serial
// channel carrying Nokia H4+: plain H4 packets including the type byte, plus type 6 (negotiation) and
// type 7 (alive), every packet even-padded by Nokia's own LDD. Our chip is a BCM4330 on UART-B speaking
// plain H4, already patched and given its BD_ADDR by the variant (totoro_bt.cpp). So this channel:
//   - Read (request 0): completes with exactly one H4 packet from the chip (type byte included, no pad);
//   - Write (request 1): type 6 -> answers the negotiation itself, claiming a BCM2048 A1 (man_id 0x04,
//     ver_id 0x12); type 7 -> answers alive; type 1 with a vendor opcode (OGF 0x3F, 0xFC00-0xFFFF) ->
//     answers Command Complete "success" itself (Hci.dll's BCM2048 patch RAM, BD_ADDR, PCM and baud
//     commands must not reach the BCM4330); everything else goes to the chip unchanged;
//   - controls 0/1 keep a TCommConfigV01 (the baud Hci.dll asks for is ignored: UART-B stays at 115200),
//     3 reports CTS set (Hci.dll waits up to 1 s for it), 9 (power off) leaves the chip on.
// Board config: bt.enable=1 (the variant refuses the transport otherwise).

#include <kernel/kernel.h>
#include <d32comm.h>
#include <syborg.h>

_LIT(KBc02Name, "BC02");
_LIT(KBc02QueName, "bt_driver");
const TInt KBc02Major = 1, KBc02Minor = 1, KBc02Build = 541;

const TInt KMaxPacket = 1100;			// ACL: 5 + 1021 (BCM4330), events: 3 + 255
const TUint32 KQueueSize = 16384;		// packets for the client, each [len lo][len hi][bytes]
const TUint8 KManId = 0x04;				// BCM2048 in Nokia H4+ (Linux hci_nokia.c)
const TUint8 KVerId = 0x12;				// A1: Hci.dll's traced path
const TUint KSignalsIn = KSignalCTS | KSignalDSR | KSignalDCD;
const TInt KVendorLogMax = 12;			// "BC02: vendor" log lines (the rest are counted)

static TDfcQue* Bc02Que;

class DBc02Channel : public DLogicalChannel
	{
public:
	DBc02Channel();
	~DBc02Channel();
protected:
	virtual TInt DoCreate(TInt aUnit, const TDesC8* aInfo, const TVersion& aVer);
	virtual void HandleMsg(TMessageBase* aMsg);
private:
	TInt DoRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* a1, TAny* a2);
	TInt DoControl(TInt aFunction, TAny* a1, TAny* a2);
	void DoCancel(TUint aMask);
	static void Notify(TAny* aPtr);			// ISR context
	static void ServiceDfc(TAny* aPtr);
	void Service();
	void ParseByte(TUint8 aByte);
	void PacketFromChip();
	TBool Enqueue(const TUint8* aPkt, TInt aLen);
	void TryCompleteRead();
	void HostPacket(const TUint8* aPkt, TInt aLen);
	void ContinueWrite();
	void CompleteWrite(TInt aReason);
	void History(TUint32 aItem);
private:
	DThread* iClient;
	TDfc iServiceDfc;
	TBool iTransportOpen;
	STotoroBtStats* iStats;
	// chip -> client
	TUint8 iParse[KMaxPacket];
	TInt iParseLen, iParseNeed;
	TUint8* iQueue;
	TUint32 iQHead, iQTail;				// byte indices, iQHead - iQTail bytes used
	TRequestStatus* iReadStatus;
	TAny* iReadDes;
	TUint8 iRead[KMaxPacket];			// the packet being handed to the client (not on the DFC stack)
	// client -> chip
	TUint8 iWrite[KMaxPacket];
	TInt iWriteLen, iWriteDone;
	TRequestStatus* iWriteStatus;
	TRequestStatus* iSignalStatus;		// request 3: never completes by itself
	TCommConfigV01 iConfig;
	TUint iSignalsOut;
	TInt iVendorLogged;
	};

// ---- the factory ---------------------------------------------------------------------------------
class DBc02Factory : public DLogicalDevice
	{
public:
	DBc02Factory()
		{
		iVersion = TVersion(KBc02Major, KBc02Minor, KBc02Build);
		iParseMask = KDeviceAllowUnit;	// no PDD: the variant owns the UART
		iUnitsMask = 0xffffffff;		// Hci.dll's unit is a flag word (bit 2 power, bit 3 sleep)
		}
	virtual TInt Install()
		{
		if (!Bc02Que)
			{
			const TInt r = Kern::DfcQCreate(Bc02Que, 27, &KBc02QueName);
			if (r != KErrNone)
				return r;
			}
		return SetName(&KBc02Name);
		}
	virtual void GetCaps(TDes8& /*aDes*/) const
		{
		}
	virtual TInt Create(DLogicalChannelBase*& aChannel)
		{
		aChannel = new DBc02Channel;
		return aChannel ? KErrNone : KErrNoMemory;
		}
	};

DECLARE_STANDARD_LDD()
	{
	return new DBc02Factory;
	}

// ---- the channel ---------------------------------------------------------------------------------
DBc02Channel::DBc02Channel()
	: iServiceDfc(ServiceDfc, this, 1)
	{
	}

DBc02Channel::~DBc02Channel()
	{
	if (iTransportOpen)
		TotoroBtClose();					// no more Notify after this
	iServiceDfc.Cancel();
	Kern::Free(iQueue);
	if (iClient)
		{
		DThread* client = iClient;
		iClient = NULL;
		client->Close(NULL);
		}
	Kern::Printf("BC02: closed (to client %d, from client %d, vendor answered %d)",
				 iStats ? iStats->iToClient : 0, iStats ? iStats->iFromClient : 0, iStats ? iStats->iVendor : 0);
	}

TInt DBc02Channel::DoCreate(TInt aUnit, const TDesC8* /*aInfo*/, const TVersion& aVer)
	{
	if (!Kern::CurrentThreadHasCapability(ECapabilityCommDD, __PLATSEC_DIAGNOSTIC_STRING("BC02.LDD needs CommDD")))
		return KErrPermissionDenied;
	if (!Kern::QueryVersionSupported(TVersion(KBc02Major, KBc02Minor, KBc02Build), aVer))
		return KErrNotSupported;
	iQueue = (TUint8*)Kern::Alloc(KQueueSize);
	if (!iQueue)
		return KErrNoMemory;
	iClient = &Kern::CurrentThread();
	iClient->Open();
	iStats = TotoroBtStats();
	iConfig.iRate = EBps115200;
	iConfig.iDataBits = EData8;
	iConfig.iStopBits = EStop1;
	iConfig.iParity = EParityNone;
	iConfig.iHandshake = KConfigObeyCTS;
	iSignalsOut = KSignalRTS | KSignalDTR;
	SetDfcQ(Bc02Que);
	iServiceDfc.SetDfcQ(Bc02Que);
	iMsgQ.Receive();
	Kern::Printf("BC02: open, unit %x, version %d.%d.%d: bringing the BCM4330 up", aUnit,
				 aVer.iMajor, aVer.iMinor, aVer.iBuild);
	const TInt r = TotoroBtOpen(Notify, this);	// may take ~10 s the first time (patchram)
	if (r != KErrNone)
		{
		Kern::Printf("BC02: transport open failed %d", r);
		return r;
		}
	iTransportOpen = ETrue;
	Kern::Printf("BC02: ready (H4+ shim: man_id %02x ver_id %02x, vendor commands answered here)", KManId, KVerId);
	return KErrNone;
	}

void DBc02Channel::HandleMsg(TMessageBase* aMsg)
	{
	TThreadMessage& m = *(TThreadMessage*)aMsg;
	const TInt id = m.iValue;
	if (id == (TInt)ECloseMsg)
		{
		DoCancel(0xF);
		m.Complete(KErrNone, EFalse);
		return;
		}
	if (id == KMaxTInt)
		{
		DoCancel(m.Int0());
		m.Complete(KErrNone, ETrue);
		return;
		}
	if (id < 0)
		{
		TRequestStatus* pS = (TRequestStatus*)m.Ptr0();
		const TInt r = DoRequest(~id, pS, m.Ptr1(), m.Ptr2());
		if (r != KErrNone)
			Kern::RequestComplete(iClient, pS, r);
		m.Complete(KErrNone, ETrue);
		return;
		}
	m.Complete(DoControl(id, m.Ptr0(), m.Ptr1()), ETrue);
	}

void DBc02Channel::History(TUint32 aItem)
	{
	iStats->iHistory[iStats->iHistoryPos++ % KBtHistory] = aItem;
	}

TInt DBc02Channel::DoRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* a1, TAny* a2)
	{
	switch (aReqNo)
		{
	case 0:		// Read one packet
		if (iReadStatus)
			return KErrInUse;
		iReadStatus = aStatus;
		iReadDes = a1;
		TryCompleteRead();
		return KErrNone;
	case 1:		// Write one packet: a1 const TDesC8*, a2 TInt* length
		{
		if (iWriteStatus)
			return KErrInUse;
		if (!a1)
			return KErrArgument;
		TPtr8 buf(iWrite, KMaxPacket);
		TInt r = Kern::ThreadDesRead(iClient, a1, buf, 0);
		if (r != KErrNone)
			return r;
		TInt len = buf.Length();
		if (a2)
			{
			TInt want = 0;
			if (Kern::ThreadRawRead(iClient, a2, &want, sizeof(want)) == KErrNone && want > 0 && want < len)
				len = want;
			}
		iWriteStatus = aStatus;
		++iStats->iFromClient;
		HostPacket(iWrite, len);
		return KErrNone;
		}
	case 2:		// Nokia: synchronous line query (a1 0, a2 2); answer "OK"
		Kern::RequestComplete(iClient, aStatus, KErrNone);
		return KErrNone;
	case 3:		// NotifySignalChange: our signals never change
		if (iSignalStatus)
			return KErrInUse;
		iSignalStatus = aStatus;
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}

void DBc02Channel::DoCancel(TUint aMask)
	{
	if ((aMask & 1) && iReadStatus)
		Kern::RequestComplete(iClient, iReadStatus, KErrCancel);
	if ((aMask & 2) && iWriteStatus)
		{
		iWriteLen = iWriteDone = 0;			// bytes already in the TX ring still go out
		Kern::RequestComplete(iClient, iWriteStatus, KErrCancel);
		}
	if ((aMask & 8) && iSignalStatus)
		Kern::RequestComplete(iClient, iSignalStatus, KErrCancel);
	}

TInt DBc02Channel::DoControl(TInt aFunction, TAny* a1, TAny* a2)
	{
	switch (aFunction)
		{
	case 0:		// get TCommConfigV01
		{
		TInt max = Kern::ThreadGetDesMaxLength(iClient, a1);
		if (max < 0)
			return max;
		TPtrC8 cfg((const TUint8*)&iConfig, Min(max, (TInt)sizeof(iConfig)));
		return Kern::ThreadDesWrite(iClient, a1, cfg, 0);
		}
	case 1:		// set TCommConfigV01: kept, the UART stays at 115200
		{
		TCommConfigV01 c;
		memclr(&c, sizeof(c));
		TPtr8 p((TUint8*)&c, sizeof(c));
		TInt r = Kern::ThreadDesRead(iClient, a1, p, 0);
		if (r != KErrNone)
			return r;
		if (c.iRate != iConfig.iRate || c.iSpecialRate != iConfig.iSpecialRate)
			Kern::Printf("BC02: config rate %x special %d (UART-B stays at 115200)", c.iRate, c.iSpecialRate);
		iConfig = c;
		return KErrNone;
		}
	case 2:		// caps: not used by Hci.dll
		return KErrNotSupported;
	case 3:		// signals: CTS always set
		return KSignalsIn | iSignalsOut;
	case 4:		// set / clear output signals
		{
		const TUint set = (TUint)a1, clear = (TUint)a2;
		if (set & clear)
			return KErrArgument;
		iSignalsOut = (iSignalsOut | set) & ~clear;
		return KErrNone;
		}
	case 5:		// bytes waiting for the client
		return (TInt)(iQHead - iQTail);
	case 6:		// reset buffers (Hci.dll: after the negotiation's baud switch)
		iQHead = iQTail = 0;
		return KErrNone;
	case 7:		// receive buffer length
		return (TInt)KQueueSize;
	case 8:		// set receive buffer length: fixed
		return KErrNone;
	case 9:		// power off: the BCM4330 stays powered (re-patching takes ~10 s)
		Kern::Printf("BC02: power off requested, chip stays on");
		return KErrNone;
	case 10:
		return 0;
	case 11:	// idle sleep on (a1 = timeout ms) / off: no sleep protocol yet
	case 12:
	case 13:
	case 14:
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}

// ---- host packets -------------------------------------------------------------------------------
void DBc02Channel::HostPacket(const TUint8* aPkt, TInt aLen)
	{
	if (aLen < 1)
		{
		CompleteWrite(KErrArgument);
		return;
		}
	switch (aPkt[0])
		{
	case 6:		// H4+ negotiation: 06 0a 00 <baud 2> 00 00 <proto> <clk 2> ff ff
		{
		++iStats->iNegotiations;
		History(0x06000000);
		const TUint8 baudLo = aLen > 3 ? aPkt[3] : 0, baudHi = aLen > 4 ? aPkt[4] : 0;
		const TUint8 proto = aLen > 7 ? aPkt[7] : 'L';
		const TUint8 clkLo = aLen > 8 ? aPkt[8] : 0, clkHi = aLen > 9 ? aPkt[9] : 0;
		// NEG_ACK: 06 0c 20 <baud 2> 00 00 <proto> <clk 2> 00 00 <man_id> <ver_id>
		const TUint8 ack[14] = { 0x06, 0x0c, 0x20, baudLo, baudHi, 0, 0, proto, clkLo, clkHi, 0, 0, KManId, KVerId };
		Kern::Printf("BC02: H4+ negotiation (baud field %02x%02x, proto %c): ack man_id %02x ver_id %02x",
					 baudHi, baudLo, proto, KManId, KVerId);
		Enqueue(ack, sizeof(ack));
		CompleteWrite(KErrNone);
		break;
		}
	case 7:		// H4+ alive: 07 02 55 00 -> 07 02 cc 00
		{
		++iStats->iAlive;
		History(0x07000000);
		static const TUint8 resp[4] = { 0x07, 0x02, 0xcc, 0x00 };
		Enqueue(resp, sizeof(resp));
		CompleteWrite(KErrNone);
		break;
		}
	case 1:		// HCI command
		{
		const TUint16 op = aLen >= 3 ? (TUint16)(aPkt[1] | (aPkt[2] << 8)) : 0;
		if ((op >> 10) == 0x3F)
			{
			++iStats->iVendor;
			History(0x02000000 | op);
			if (iVendorLogged++ < KVendorLogMax)
				Kern::Printf("BC02: vendor %04x (%d bytes) answered here", op, aLen);
			const TUint8 cc[7] = { 0x04, 0x0e, 0x04, 0x01, (TUint8)op, (TUint8)(op >> 8), 0x00 };
			Enqueue(cc, sizeof(cc));
			CompleteWrite(KErrNone);
			break;
			}
		History(0x01000000 | op);
		iWriteLen = aLen;
		iWriteDone = 0;
		ContinueWrite();
		break;
		}
	case 2:		// ACL data
	case 3:		// SCO data
		++iStats->iAcl;
		iWriteLen = aLen;
		iWriteDone = 0;
		ContinueWrite();
		break;
	default:
		++iStats->iBadType;
		Kern::Printf("BC02: dropped host packet type %02x (%d bytes)", aPkt[0], aLen);
		CompleteWrite(KErrNone);
		break;
		}
	}

void DBc02Channel::ContinueWrite()
	{
	if (!iWriteStatus || iWriteDone >= iWriteLen)
		return;
	const TInt n = TotoroBtWrite(iWrite + iWriteDone, iWriteLen - iWriteDone);
	if (n < 0)
		{
		CompleteWrite(n);
		return;
		}
	iWriteDone += n;
	if (iWriteDone >= iWriteLen)
		CompleteWrite(KErrNone);			// all in the TX ring; the ISR sends it
	}

void DBc02Channel::CompleteWrite(TInt aReason)
	{
	iWriteLen = iWriteDone = 0;
	if (iWriteStatus)
		Kern::RequestComplete(iClient, iWriteStatus, aReason);
	}

// ---- chip packets -------------------------------------------------------------------------------
// One history word for an H4 event packet (04 code len params...): see STotoroBtStats in syborg.h.
static TUint32 EventItem(const TUint8* aPkt, TInt aLen)
	{
	const TUint8 code = aPkt[1];
	const TUint8* p = aPkt + 3;						// parameters
	const TInt n = aLen - 3;
	TUint32 low = 0;
	if (code == 0x0E && n >= 3)						// Command Complete: ncmd, opcode
		low = p[1] | (p[2] << 8);
	else if (code == 0x0F && n >= 4)				// Command Status: status, ncmd, opcode
		low = p[2] | (p[3] << 8);
	else
		{
		const TUint8 status = n >= 1 ? p[0] : 0;
		TUint8 detail = 0;
		if (code == 0x05 && n >= 4)					// Disconnection Complete: status, handle, reason
			detail = p[3];
		else if (code == 0x08 && n >= 4)			// Encryption Change: status, handle, on
			detail = p[3];
		else if (code == 0x18 && n >= 23)			// Link Key Notification: bdaddr, key, key type
			detail = p[22];
		else if (code == 0x04 && n >= 10)			// Connection Request: bdaddr, class, link type
			detail = p[9];
		else if (code == 0x03 && n >= 10)			// Connection Complete: status, handle, bdaddr, link type
			detail = p[9];
		const TBool hasStatus = code == 0x03 || code == 0x05 || code == 0x06 || code == 0x07 || code == 0x08
							 || code == 0x0B || code == 0x0C || code == 0x1C || code == 0x1D;
		low = ((hasStatus ? status : 0) << 8) | detail;
		}
	return 0x04000000 | (code << 16) | low;
	}

void DBc02Channel::Notify(TAny* aPtr)
	{
	((DBc02Channel*)aPtr)->iServiceDfc.Add();
	}

void DBc02Channel::ServiceDfc(TAny* aPtr)
	{
	((DBc02Channel*)aPtr)->Service();
	}

void DBc02Channel::Service()
	{
	TUint8 buf[256];
	TInt n;
	while ((n = TotoroBtRead(buf, sizeof(buf))) > 0)
		for (TInt i = 0; i < n; i++)
			ParseByte(buf[i]);
	ContinueWrite();
	TryCompleteRead();
	}

// H4 framing: type 2 ACL (4-byte header, length at 3..4), 3 SCO (3, length at 3), 4 event (2, length at 2)
void DBc02Channel::ParseByte(TUint8 aByte)
	{
	if (iParseLen == 0)
		{
		if (aByte == 2)
			iParseNeed = 5;
		else if (aByte == 3)
			iParseNeed = 4;
		else if (aByte == 4)
			iParseNeed = 3;
		else
			{
			++iStats->iBadType;					// out of sync: skip to the next packet indicator
			return;
			}
		}
	iParse[iParseLen++] = aByte;
	if (iParseLen < iParseNeed)
		return;
	if (iParseLen == iParseNeed)
		{
		const TUint8 t = iParse[0];
		const TInt total = t == 2 ? 5 + (iParse[3] | (iParse[4] << 8))
						 : t == 3 ? 4 + iParse[3]
						 : 3 + iParse[2];
		if (total > KMaxPacket)
			{
			Kern::Printf("BC02: chip packet type %d length %d too long, resync", t, total);
			++iStats->iBadType;
			iParseLen = 0;
			return;
			}
		if (total > iParseNeed)
			{
			iParseNeed = total;
			return;
			}
		}
	PacketFromChip();
	iParseLen = 0;
	}

void DBc02Channel::PacketFromChip()
	{
	if (iParse[0] == 4)
		History(EventItem(iParse, iParseLen));
	if (!Enqueue(iParse, iParseLen))
		Kern::Printf("BC02: client queue full, dropped a type %d packet", iParse[0]);
	}

TBool DBc02Channel::Enqueue(const TUint8* aPkt, TInt aLen)
	{
	if (iQHead - iQTail + 2 + aLen > KQueueSize)
		{
		++iStats->iRxOverflow;
		return EFalse;
		}
	TUint32 h = iQHead;
	iQueue[h++ & (KQueueSize - 1)] = (TUint8)aLen;
	iQueue[h++ & (KQueueSize - 1)] = (TUint8)(aLen >> 8);
	for (TInt i = 0; i < aLen; i++)
		iQueue[h++ & (KQueueSize - 1)] = aPkt[i];
	iQHead = h;
	TryCompleteRead();
	return ETrue;
	}

void DBc02Channel::TryCompleteRead()
	{
	if (!iReadStatus || iQHead == iQTail)
		return;
	TUint32 t = iQTail;
	TInt len = iQueue[t++ & (KQueueSize - 1)];
	len |= iQueue[t++ & (KQueueSize - 1)] << 8;
	TUint8* const pkt = iRead;
	for (TInt i = 0; i < len; i++)
		pkt[i] = iQueue[t++ & (KQueueSize - 1)];
	iQTail = t;
	TInt r = KErrNone;
	const TInt max = Kern::ThreadGetDesMaxLength(iClient, iReadDes);
	if (max < 0)
		r = max;
	else if (len > max)
		r = KErrOverflow;
	else
		r = Kern::ThreadDesWrite(iClient, iReadDes, TPtrC8(pkt, len), 0);
	++iStats->iToClient;
	Kern::RequestComplete(iClient, iReadStatus, r);
	}
