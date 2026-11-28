// totoro (Samsung GT-S5360, symbian-s5360): wlanldd.ldd stand-in for the Nokia 5800's WLAN engine.
// Original code (MIT). Interface facts: docs/drivers/wlan-interface.md (from disassembly of the 5800's own
// WlmServerSrv.dll / WlanPkt.drv / wlanldd.ldd; no Nokia code here).
//
// The 5800's wlanldd.ldd holds Nokia's UMAC (802.11 MLME) over a TI WHA PDD. Our chip, a BCM4330, does MLME
// in its firmware, so this LDD implements the user-facing API directly on top of the variant's Wi-Fi
// transport (totoro_wifi.cpp: TotoroWifiOpen / TotoroWifiIoctl, events and data frames by callback):
//   - factory "wlan", unit 1 = management (WlmServerSrv), unit 0 = data (WlanPkt.drv), TVersion not checked;
//   - each channel maps a 0xBAB4-byte shared block (DoControl 3): TX buffer + 30 RX buffers of 0x604 bytes;
//   - unit 1: req 0 indication (one TUint32), 1 RX frames, 2 TX frame, 3 command (OID message, 0x6c bytes),
//     4 init (the TI firmware blobs: ignored), 5 finit; cancel 1 indication, 2 RX;
//   - unit 0: DoControl 0 = 3 zero bytes + MAC; req 0 RX, 1 TX; cancel 2 RX, 4 TX.
// Round 1 (2026-11-22): init, configure and the tuning OIDs, scan (firmware escan -> 802.11 beacon frames in
// the management RX buffers, then indication 11 "scan completed"). Connect and data come next.

#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include <syborg.h>
#include "wlanldd.h"

_LIT(KWlanName, "wlan");

static TDfcQue* WlanQue;
class DWlanChannel;
static DWlanChannel* MgmtChannel;			// unit 1 (events and scan results go there)
static DWlanChannel* DataChannel;			// unit 0

// ---- the factory ---------------------------------------------------------------------------------
class DWlanFactory : public DLogicalDevice
	{
public:
	DWlanFactory()
		{
		iVersion = TVersion(1, 0, 0);
		iParseMask = KDeviceAllowUnit;			// no PDD: the variant owns SDIO1
		iUnitsMask = 0x3;						// units 0 (data) and 1 (management)
		}
	virtual TInt Install()
		{
		const TInt r = TotoroWlanDfcQ(WlanQue);	// the variant keeps it across our unload/reload cycles
		if (r != KErrNone)
			return r;
		++TotoroWlanStats()->iLddLoads;
		return SetName(&KWlanName);
		}
	virtual void GetCaps(TDes8& /*aDes*/) const
		{
		}
	virtual TInt Create(DLogicalChannelBase*& aChannel);
	};

DECLARE_STANDARD_LDD()
	{
	return new DWlanFactory;
	}

// ---- the channel ---------------------------------------------------------------------------------
DWlanChannel::DWlanChannel()
	: iEventDfc(EventDfcFn, this, 1),
	  iConnectTimer(ConnectTimerFn, this),
	  iConnectDfc(ConnectTimeoutDfcFn, this, 1)
	{
	}

TInt DWlanFactory::Create(DLogicalChannelBase*& aChannel)
	{
	aChannel = new DWlanChannel;
	return aChannel ? KErrNone : KErrNoMemory;
	}

DWlanChannel::~DWlanChannel()
	{
	if (iUnit == KWlanUnitMgmt)
		{
		iConnectTimer.Cancel();
		iConnectDfc.Cancel();
		if (iTransportOpen)
			TotoroWifiClose();					// the chip stays up; no more callbacks
		iEventDfc.Cancel();
		const TInt irq = NKern::DisableAllInterrupts();
		if (MgmtChannel == this)
			MgmtChannel = NULL;
		NKern::RestoreInterrupts(irq);
		}
	else if (DataChannel == this)
		DataChannel = NULL;
	delete iBlock;
	Kern::Free(iEvents);
	if (iClient)
		{
		DThread* client = iClient;
		iClient = NULL;
		client->Close(NULL);
		}
	Kern::Printf("WLAN: unit %d closed (commands %d, indications %d, mgmt frames %d, scans %d)",
				 iUnit, iCommands, iIndications, iMgmtFrames, iScans);
	}

TInt DWlanChannel::DoCreate(TInt aUnit, const TDesC8* /*aInfo*/, const TVersion& /*aVer*/)
	{
	++TotoroWlanStats()->iChannels;
	if (aUnit != KWlanUnitData && aUnit != KWlanUnitMgmt)
		return KErrNotSupported;
	const TInt irq = NKern::DisableAllInterrupts();
	DWlanChannel*& slot = aUnit == KWlanUnitMgmt ? MgmtChannel : DataChannel;
	const TBool busy = slot != NULL;
	if (!busy)
		slot = this;
	NKern::RestoreInterrupts(irq);
	if (busy)
		return KErrInUse;
	iUnit = aUnit;
	iClient = &Kern::CurrentThread();
	iClient->Open();
	if (aUnit == KWlanUnitMgmt)
		{
		iEvents = (TUint8*)Kern::Alloc(KEventRing);
		if (!iEvents)
			return KErrNoMemory;
		}
	SetDfcQ(WlanQue);
	iEventDfc.SetDfcQ(WlanQue);
	iConnectDfc.SetDfcQ(WlanQue);
	iMsgQ.Receive();
	if (aUnit == KWlanUnitMgmt)
		{
		++TotoroWlanStats()->iOpens;
		SyncStats();
		}
	Kern::Printf("WLAN: unit %d open", aUnit);
	return KErrNone;
	}

void DWlanChannel::SyncStats()
	{
	if (iUnit != KWlanUnitMgmt)
		return;
	STotoroWlanStats& s = *TotoroWlanStats();
	s.iCommands = iCommands;
	s.iIndications = iIndications;
	s.iScans = iScans;
	s.iScanResults = iScanResults;
	s.iScanDup = iScanDup;
	s.iScanDropped = iScanDropped;
	s.iScanBadEvents = iScanBadEvents;
	s.iInitErr = iInitErr;
	s.iSetupErr = iSetupErr;
	s.iScanStartErr = iScanStartErr;
	s.iScanStatus = iScanStatus;
	s.iEvents = iEventsSeen;
	s.iBssVersion = iBssVersion;
	s.iEventVersion = iEventVersion;
	s.iRxDelivered = iRxDeliveredCount;
	}

void DWlanChannel::HandleMsg(TMessageBase* aMsg)
	{
	TThreadMessage& m = *(TThreadMessage*)aMsg;
	const TInt id = m.iValue;
	if (id == (TInt)ECloseMsg)
		{
		DoCancel(0xFF);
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
		const TInt r = iUnit == KWlanUnitMgmt ? MgmtRequest(~id, pS, m.Ptr1(), m.Ptr2())
											   : DataRequest(~id, pS, m.Ptr1(), m.Ptr2());
		if (r != KErrNone)
			Kern::RequestComplete(iClient, pS, r);
		m.Complete(KErrNone, ETrue);
		return;
		}
	m.Complete(iUnit == KWlanUnitMgmt ? MgmtControl(id, m.Ptr0()) : DataControl(id, m.Ptr0()), ETrue);
	}

void DWlanChannel::Complete(TRequestStatus*& aStatus, TInt aReason)
	{
	if (aStatus)
		Kern::RequestComplete(iClient, aStatus, aReason);
	}

void DWlanChannel::DoCancel(TUint aMask)
	{
	if (iUnit == KWlanUnitMgmt)
		{
		if (aMask & 1)
			{
			iIndHead = iIndTail = 0;			// Nokia's LDD flushes the indication queue on this cancel
			Complete(iIndStatus, KErrCancel);
			}
		if (aMask & 2)
			Complete(iRxStatus, KErrCancel);
		if (aMask & 0x80)
			{
			iConnectTimer.Cancel();
			iConnectDfc.Cancel();
			iConnecting = EFalse;
			Complete(iCmdStatus, KErrCancel);
			Complete(iTxStatus, KErrCancel);
			}
		}
	else
		{
		if (aMask & 2)
			Complete(iRxStatus, KErrCancel);
		if (aMask & 4)
			Complete(iTxStatus, KErrCancel);
		}
	}

// ---- the shared block (both units) ---------------------------------------------------------------
TInt DWlanChannel::MapBlock(TAny* aUserPtr)
	{
	if (!aUserPtr)
		return KErrArgument;
	if (!iBlock)
		{
		const TInt r = DSharedIoBuffer::New(iBlock, KBlockSize, KBlockAttribs);
		if (r != KErrNone)
			{
			iBlock = NULL;
			return r;
			}
		}
	if (!iBlock->iUserAddress)
		{
		// the client's process: DoControl runs in our DFC thread, so Kern::CurrentProcess() would be the kernel
		// (handset 2026-11-22: the engine faulted reading [block+0x28] at 0x55600028, KERN-EXEC 3)
		const TInt r = iBlock->UserMap(iClient->iOwningProcess);
		if (r != KErrNone)
			return r;
		}
	TUint8* b = (TUint8*)iBlock->iAddress;
	memclr(b, KBlockSize);
	PutU32(b + KBlkTxPtr, iBlock->KernelToUser(iBlock->iAddress + KBlkTxBuf));
	PutU32(b + KBlkRxPool, iBlock->KernelToUser(iBlock->iAddress + KBlkRxBufs));
	iRxFree = (1u << KRxBuffers) - 1;
	iRxReadyCount = 0;
	iRxDelivered = 0;
	const TUint32 user = iBlock->KernelToUser(iBlock->iAddress);
	return Kern::ThreadRawWrite(iClient, aUserPtr, &user, sizeof(user), iClient);
	}

TInt DWlanChannel::UnmapBlock()
	{
	if (iBlock && iBlock->iUserAddress)
		iBlock->UserUnmap();
	return KErrNone;
	}

// One RX buffer for a frame of aType (1 Ethernet II, 2 802.11): returns its index or -1 (all 30 in use)
TInt DWlanChannel::RxAlloc()
	{
	for (TInt i = 0; i < KRxBuffers; i++)
		if (iRxFree & (1u << i))
			{
			iRxFree &= ~(1u << i);
			return i;
			}
	return -1;
	}

TUint8* DWlanChannel::RxBuf(TInt aIndex)
	{
	return (TUint8*)(iBlock->iAddress + KBlkRxBufs + aIndex * KBufSize);
	}

// Queue a received frame for the client: buffer {type, len, -, data at +0xa, UP at 0x5fc, RCPI at 0x600}
TBool DWlanChannel::RxQueue(TUint32 aType, const TUint8* aFrame, TInt aLen, TUint32 aUp, TUint32 aRcpi)
	{
	if (!iBlock || aLen <= 0 || aLen > KBufDataMax || iRxReadyCount >= KRxBuffers)
		return EFalse;
	const TInt idx = RxAlloc();
	if (idx < 0)
		return EFalse;
	TUint8* buf = RxBuf(idx);
	PutU32(buf + KBufType, aType);
	PutU32(buf + KBufLen, (TUint32)aLen);
	buf[KBufFlags] = buf[KBufFlags + 1] = 0;
	memcpy(buf + KBufData, aFrame, aLen);
	PutU32(buf + KBufUp, aUp);
	PutU32(buf + KBufRcpi, aRcpi);
	iRxReady[iRxReadyCount++] = (TUint8)idx;
	RxTryComplete();
	return ETrue;
	}

// An RX request frees what the previous completion listed, then completes at once if frames are waiting
void DWlanChannel::RxRequest(TRequestStatus* aStatus)
	{
	iRxFree |= iRxDelivered;
	iRxDelivered = 0;
	iRxStatus = aStatus;
	RxTryComplete();
	if (iUnit == KWlanUnitMgmt)
		MaybeScanCompleted();					// a finished scan waits for this re-arm (bcm4330-scan.md)
	}

void DWlanChannel::RxTryComplete()
	{
	if (!iRxStatus || !iRxReadyCount || !iBlock)
		return;
	// The engine's frame-RX AO has priority 20 (EPriorityHigh), above the command AO (0), and only registers its
	// scan frame handler after the Scan OID completes: hold results until ScanDone (or a full 30-frame batch) so
	// an early probe response cannot beat the Scan OID completion and be dropped silently.
	if (iUnit == KWlanUnitMgmt && iScanning && iRxReadyCount < KRxBuffers)
		return;
	TUint8* b = (TUint8*)iBlock->iAddress;
	for (TInt i = 0; i < iRxReadyCount; i++)
		{
		b[KBlkRxList + i] = iRxReady[i];
		iRxDelivered |= 1u << iRxReady[i];
		}
	PutU32(b + KBlkRxCount, (TUint32)iRxReadyCount);
	PutU32(b + KBlkRxPos, 0);
	iRxDeliveredCount += iRxReadyCount;
	iRxReadyCount = 0;
	Complete(iRxStatus, KErrNone);
	SyncStats();
	}

void DWlanChannel::TxFrame(TRequestStatus* aStatus, TBool aMgmt)
	{
	TInt r = KErrNone;
	if (aMgmt)
		++TotoroWlanStats()->iEapolTxAtt;
	if (iBlock)
		{
		const TUint8* buf = (const TUint8*)(iBlock->iAddress + KBlkTxBuf);
		const TUint32 len = GetU32(buf + KBufLen);
		const TUint32 up = GetU32(buf + KBufUp);
		if (len > 0 && len <= (TUint32)KBufDataMax)
			{
			r = TotoroWifiSendData(buf + KBufData, (TInt)len, (TUint8)up);
			if (aMgmt)
				{
				++iEapolTx;
				STotoroWlanStats& es = *TotoroWlanStats();
				++es.iEapolTx;
				// message 2: the first EAPOL TX after the connect's message 1 (WF H lines)
				if (es.iEapolM1Len && !es.iEapolM2Len)
					{
					const TUint32 n = len < sizeof(es.iEapolM2) ? len : sizeof(es.iEapolM2);
					memcpy(es.iEapolM2, buf + KBufData, n);
					es.iEapolM2Len = (TUint16)len;
					}
				// after it is on its way: the RSN/WPA IE the firmware really sent in the association request
				if (es.iAssocPending)
					{
					es.iAssocPending = 0;
					WlanReadAssocIe();
					}
				}
			else
				{
				++iDataTx;
				STotoroWlanStats& ds = *TotoroWlanStats();
				++ds.iDataTx;
				if (!ds.iDataTx0Len)
					{
					ds.iDataTx0Len = (TUint16)len;
					ds.iDataTx0Up = (TUint16)up;
					memcpy(ds.iDataTx0, buf + KBufData, len < 32 ? len : 32);
					}
				}
			}
		}
	Kern::RequestComplete(iClient, aStatus, r);
	if (aMgmt)
		SyncStats();
	}

void DWlanChannel::DeliverDataRx(const TUint8* aFrame, TInt aLen, TUint32 aUp)
	{
	if (DataChannel)
		DataChannel->RxQueue(KFrameEthernet, aFrame, aLen, aUp, 0);
	}

// ---- indications (unit 1, req 0: one TUint32) -----------------------------------------------------
void DWlanChannel::Indicate(TUint32 aCode)
	{
	if (iIndHead - iIndTail >= (TUint32)KIndQueue)
		return;
	iInd[iIndHead++ % KIndQueue] = aCode;
	++iIndications;
	IndTryComplete();
	SyncStats();
	}

void DWlanChannel::IndTryComplete()
	{
	if (!iIndStatus || iIndHead == iIndTail)
		return;
	const TUint32 code = iInd[iIndTail++ % KIndQueue];
	const TInt r = Kern::ThreadRawWrite(iClient, iIndPtr, &code, sizeof(code), iClient);
	Complete(iIndStatus, r);
	}

// ---- unit 1 ---------------------------------------------------------------------------------------
TInt DWlanChannel::MgmtControl(TInt aFunction, TAny* a1)
	{
	switch (aFunction)
		{
	case 3:
		return MapBlock(a1);
	case 4:
		return UnmapBlock();
	default:
		return KErrNotSupported;
		}
	}

TInt DWlanChannel::MgmtRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* a1, TAny* a2)
	{
	switch (aReqNo)
		{
	case 0:		// indication
		if (iIndStatus)
			return KErrInUse;
		iIndStatus = aStatus;
		iIndPtr = a1;
		IndTryComplete();
		return KErrNone;
	case 1:		// receive management frames
		if (iRxStatus)
			return KErrInUse;
		RxRequest(aStatus);
		return KErrNone;
	case 2:		// send a management frame (EAPOL)
		TxFrame(aStatus, ETrue);
		return KErrNone;
	case 3:		// command (OID message)
		return Command(aStatus, a1, a2);
	case 4:		// init system: the TI firmware blobs are not ours; bring the BCM4330 up instead
		{
		const TInt r = InitSystem();
		Kern::RequestComplete(iClient, aStatus, r);
		return KErrNone;
		}
	case 5:		// finit system
		Kern::RequestComplete(iClient, aStatus, KErrNone);
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}

// The engine's first request after open: our transport, MAC, firmware set-up (wlanldd_fw.cpp)
TInt DWlanChannel::InitSystem()
	{
	if (!iTransportOpen)
		{
		const TInt r = TotoroWifiOpen(RxCallback, this);
		iInitErr = r;
		if (r != KErrNone)
			{
			SyncStats();
			Kern::Printf("WLAN: transport open failed %d", r);
			return KErrNotReady;
			}
		iTransportOpen = ETrue;
		}
	const TInt r = FirmwareSetup();
	iSetupErr = r;
	SyncStats();
	Kern::Printf("WLAN: init system: firmware set-up %d", r);
	return r;
	}

TInt DWlanChannel::Command(TRequestStatus* aStatus, TAny* aMsg, TAny* aOut)
	{
	if (iCmdStatus)
		return KErrInUse;
	memclr(iCmd, sizeof(iCmd));
	TInt r = Kern::ThreadRawRead(iClient, aMsg, iCmd, KCmdMax);
	if (r != KErrNone)
		return r;
	iCmdOut = NULL;
	iCmdOutLen = 0;
	if (aOut)
		{
		TUint32 desc[2];
		r = Kern::ThreadRawRead(iClient, aOut, desc, sizeof(desc));
		if (r != KErrNone)
			return r;
		iCmdOut = (TAny*)desc[0];
		iCmdOutLen = (TInt)desc[1];
		}
	const TUint32 oid = GetU32(iCmd);
	++iCommands;
	iCmdStatus = aStatus;
	iPendingOid = oid;
	r = Oid(oid);
	if (r != KCmdPending)
		CmdFinish(oid, r);
	return KErrNone;
	}

void DWlanChannel::CmdFinish(TUint32 aOid, TInt aReason)
	{
	if (iOidLogged < KOidLogMax)
		{
		++iOidLogged;
		Kern::Printf("WLAN: OID %08x -> %d", aOid, aReason);
		}
	STotoroWlanStats& s = *TotoroWlanStats();
	s.iOidLog[s.iOidPos++ % KWlanOidLog] = ((aOid & 0xFF) << 24) | ((TUint32)aReason & 0xFFFFFF);
	Complete(iCmdStatus, aReason);
	SyncStats();
	}

// Write aLen bytes to the command's output buffer (if the engine gave one)
TInt DWlanChannel::CmdOutput(const TAny* aData, TInt aLen)
	{
	if (!iCmdOut)
		return KErrNone;
	if (aLen > iCmdOutLen)
		aLen = iCmdOutLen;
	return Kern::ThreadRawWrite(iClient, iCmdOut, aData, aLen, iClient);
	}

TInt DWlanChannel::Oid(TUint32 aOid)
	{
	switch (aOid)
		{
	case KOidScan:
		return Scan();
	case KOidStopScan:
		return StopScan();
	case KOidConnect:
		return Connect();
	case KOidStartIbss:
		return KErrNotSupported;
	case KOidDisconnect:
		return Disconnect();
	case KOidGetLastRcpi:
		return GetLastRcpi();
	case KOidDisableUserData:
		iUserDataEnabled = EFalse;
		TotoroWlanStats()->iUserDataEnabled = 0;
		return KErrNone;
	case KOidEnableUserData:
		iUserDataEnabled = ETrue;
		TotoroWlanStats()->iUserDataEnabled = 1;
		return KErrNone;
	case KOidAddCipherKey:
		return AddCipherKey();
	case KOidGetFrameStatistics:
		{
		TUint8 zero[KFrameStatsLen];
		memclr(zero, sizeof(zero));
		return CmdOutput(zero, sizeof(zero));
		}
	case KOidConfigure:
	case KOidSetPowerMode:
	case KOidSetRcpiTrigger:
	case KOidSetTxPower:
	case KOidAddMulticast:
	case KOidRemoveMulticast:
	case KOidConfigureBssLost:
	case KOidSetTxRateAdapt:
	case KOidTxRatePolicies:
	case KOidPwrModeMgmt:
	case KOidPwrModeOverride:
	case KOidConfigureUapsd:
	case KOidConfigureTxQueue:
		return KErrNone;				// accepted; the firmware keeps its own defaults
	default:
		return KErrNotSupported;
		}
	}

// ---- unit 0 (data): round 1 only reports the MAC and maps the block -------------------------------
TInt DWlanChannel::DataControl(TInt aFunction, TAny* a1)
	{
	switch (aFunction)
		{
	case 0:		// 3 zero bytes + MAC, into a raw buffer: WlanPkt 0x838c passes TBuf8<12>::Ptr(), not the descriptor
		{		// (a descriptor write failed there and the NIF sent DHCP with source MAC 00:00:00:00:00:00)
		TUint8 cfg[9];
		memclr(cfg, sizeof(cfg));
		TotoroWifiMac(cfg + 3);
		return Kern::ThreadRawWrite(iClient, a1, cfg, sizeof(cfg), iClient);
		}
	case 3:
		return MapBlock(a1);
	case 4:
		return UnmapBlock();
	default:
		return KErrNotSupported;
		}
	}

TInt DWlanChannel::DataRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* /*a1*/, TAny* /*a2*/)
	{
	switch (aReqNo)
		{
	case 0:		// receive
		if (iRxStatus)
			return KErrInUse;
		RxRequest(aStatus);
		return KErrNone;
	case 1:		// send Ethernet II data frame
		TxFrame(aStatus, EFalse);
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}

// ---- events and data frames from the transport: copied into a ring here, handled in our DFC thread
void DWlanChannel::RxCallback(TAny* aPtr, TInt aChannel, const TUint8* aData, TInt aLen)
	{
	DWlanChannel* ch = (DWlanChannel*)aPtr;
	if ((aChannel != 1 && aChannel != 2) || aLen <= 0 || aLen > KEventMax)
		return;
	const TUint16 tag = (TUint16)aLen | (aChannel == 2 ? 0x8000 : 0);
	const TInt irq = NKern::DisableAllInterrupts();
	const TUint32 need = (TUint32)aLen + 2;
	const TBool fits = ch->iEvHead - ch->iEvTail + need <= (TUint32)KEventRing;
	TUint32 h = ch->iEvHead;
	if (fits)
		{
		ch->iEvents[h++ % KEventRing] = (TUint8)tag;
		ch->iEvents[h++ % KEventRing] = (TUint8)(tag >> 8);
		for (TInt i = 0; i < aLen; i++)
			ch->iEvents[h++ % KEventRing] = aData[i];
		ch->iEvHead = h;
		}
	else
		++ch->iEventsDropped;
	NKern::RestoreInterrupts(irq);
	if (fits)
		ch->iEventDfc.Enque();
	}

void DWlanChannel::EventDfcFn(TAny* aPtr)
	{
	DWlanChannel* ch = (DWlanChannel*)aPtr;
	for (;;)
		{
		TUint16 tag;
		const TInt irq = NKern::DisableAllInterrupts();
		if (ch->iEvHead == ch->iEvTail)
			{
			NKern::RestoreInterrupts(irq);
			break;
			}
		TUint32 t = ch->iEvTail;
		tag = ch->iEvents[t++ % KEventRing];
		tag |= ch->iEvents[t++ % KEventRing] << 8;
		const TInt len = tag & 0x7FFF;
		for (TInt i = 0; i < len; i++)
			ch->iEvent[i] = ch->iEvents[t++ % KEventRing];
		ch->iEvTail = t;
		NKern::RestoreInterrupts(irq);
		if (tag & 0x8000)
			ch->DataRx(ch->iEvent, len);
		else
			ch->Event(ch->iEvent, len);
		}
	ch->SyncStats();
	}

void DWlanChannel::ConnectTimerFn(TAny* aPtr)
	{
	((DWlanChannel*)aPtr)->iConnectDfc.Add();
	}

void DWlanChannel::ConnectTimeoutDfcFn(TAny* aPtr)
	{
	DWlanChannel* ch = (DWlanChannel*)aPtr;
	if (ch->iConnecting)
		{
		Kern::Printf("WLAN: connect timed out");
		ch->ConnectDone(KErrTimedOut, -1);
		}
	}
