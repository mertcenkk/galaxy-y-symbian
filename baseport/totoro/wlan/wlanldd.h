// totoro (Samsung GT-S5360, symbian-s5360): wlanldd.ldd stand-in, shared declarations.
// Original code (MIT). Layouts: docs/drivers/wlan-interface.md (sections 2a-2e).

#ifndef __TOTORO_WLANLDD_H__
#define __TOTORO_WLANLDD_H__

#include <kernel/kernel.h>

// units
const TInt KWlanUnitData = 0, KWlanUnitMgmt = 1;

// shared block (RFrameXferBlock) and buffers (TDataBuffer), section 2d
const TUint32 KBlockSize = 0xBAB4;
const TUint KBlockAttribs = 0xff006;			// as Nokia's LDD passes to DSharedIoBuffer::New
const TUint KBlkTxPtr = 0x00, KBlkRxPool = 0x04, KBlkRxList = 0x08, KBlkRxCount = 0x28, KBlkRxPos = 0x2c;
const TUint KBlkTxBuf = 0x38, KBlkRxBufs = 0x63c;
const TInt KRxBuffers = 30;
const TUint KBufSize = 0x604;
const TUint KBufType = 0x000, KBufLen = 0x004, KBufFlags = 0x008, KBufData = 0x00a, KBufUp = 0x5fc, KBufRcpi = 0x600;
const TInt KBufDataMax = 0x5ea;					// 1514
const TUint32 KFrameEthernet = 1, KFrameDot11 = 2, KFrameSnap = 4, KFrameTest = 8;

// management OIDs (section 2b)
enum
	{
	KOidConnect = 0x0C000000, KOidStartIbss, KOidScan, KOidStopScan, KOidDisconnect, KOidSetPowerMode,
	KOidSetRcpiTrigger, KOidSetTxPower, KOidConfigure, KOidGetLastRcpi, KOidDisableUserData,
	KOidEnableUserData, KOidAddCipherKey, KOidAddMulticast, KOidRemoveMulticast, KOidConfigureBssLost,
	KOidSetTxRateAdapt, KOidTxRatePolicies, KOidPwrModeMgmt, KOidPwrModeOverride, KOidGetFrameStatistics,
	KOidConfigureUapsd, KOidConfigureTxQueue
	};
const TInt KCmdMax = 0x6c;						// the engine allocates 0x6c bytes per message
const TInt KFrameStatsLen = 0xc4;

// indications (section 2c, LDD codes)
const TUint32 KIndMediaDisconnect = 0, KIndBeaconLost = 3, KIndBssRegained = 6, KIndPairwiseMic = 8,
	KIndGroupMic = 9, KIndScanCompleted = 11;

static inline TUint32 GetU32(const TUint8* p)
	{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((TUint32)p[3] << 24);
	}

static inline void PutU32(TUint8* p, TUint32 v)
	{
	p[0] = (TUint8)v;
	p[1] = (TUint8)(v >> 8);
	p[2] = (TUint8)(v >> 16);
	p[3] = (TUint8)(v >> 24);
	}

// wlanldd_fw.cpp: after a WPA connect's first EAPOL TX, the RSN/WPA IE of the association request the firmware
// sent ("assoc_req_ies") into STotoroWlanStats::iAssocIe (not under the transport lock)
void WlanReadAssocIe();

class DWlanChannel : public DLogicalChannel
	{
public:
	DWlanChannel();
	~DWlanChannel();
protected:
	virtual TInt DoCreate(TInt aUnit, const TDesC8* aInfo, const TVersion& aVer);
	virtual void HandleMsg(TMessageBase* aMsg);
private:
	enum { KEventRing = 32768, KEventMax = 2048, KIndQueue = 16, KOidLogMax = 40, KCmdPending = 1 };
	void Complete(TRequestStatus*& aStatus, TInt aReason);
	void DoCancel(TUint aMask);
	TInt MapBlock(TAny* aUserPtr);
	TInt UnmapBlock();
	TInt RxAlloc();
	TUint8* RxBuf(TInt aIndex);
	TBool RxQueue(TUint32 aType, const TUint8* aFrame, TInt aLen, TUint32 aUp, TUint32 aRcpi);
	void RxRequest(TRequestStatus* aStatus);
	void RxTryComplete();
	void TxFrame(TRequestStatus* aStatus, TBool aMgmt);
	void Indicate(TUint32 aCode);
	void IndTryComplete();
	TInt MgmtControl(TInt aFunction, TAny* a1);
	TInt MgmtRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* a1, TAny* a2);
	TInt DataControl(TInt aFunction, TAny* a1);
	TInt DataRequest(TInt aReqNo, TRequestStatus* aStatus, TAny* a1, TAny* a2);
	TInt InitSystem();
	TInt Command(TRequestStatus* aStatus, TAny* aMsg, TAny* aOut);
	TInt CmdOutput(const TAny* aData, TInt aLen);
	void CmdFinish(TUint32 aOid, TInt aReason);
	TInt Oid(TUint32 aOid);
	static void RxCallback(TAny* aPtr, TInt aChannel, const TUint8* aData, TInt aLen);
	static void EventDfcFn(TAny* aPtr);
	static void ConnectTimerFn(TAny* aPtr);
	static void ConnectTimeoutDfcFn(TAny* aPtr);
	// wlanldd_fw.cpp: what talks to the BCM4330 firmware
	TInt FirmwareSetup();
	TInt Scan();
	TInt StopScan();
	TInt Connect();
	TInt Disconnect();
	TInt AddCipherKey();
	TInt GetLastRcpi();
	void ConnectDone(TInt aReason, TInt32 aStatus);
	void Event(const TUint8* aData, TInt aLen);
	void DataRx(const TUint8* aData, TInt aLen);
	TBool ScanResult(const TUint8* aBss, TInt aLen);
	void ScanDone(TUint32 aStatus);
public:
	static void DeliverDataRx(const TUint8* aFrame, TInt aLen, TUint32 aUp);
	TInt iUnit;
	DThread* iClient;
	DSharedIoBuffer* iBlock;
	// RX buffers: free mask, filled-but-not-listed, listed in the last completion
	TUint32 iRxFree, iRxDelivered;
	TUint8 iRxReady[KRxBuffers];
	TInt iRxReadyCount;
	TRequestStatus* iRxStatus;
	TRequestStatus* iTxStatus;
	// unit 1
	TRequestStatus* iIndStatus;
	TAny* iIndPtr;
	TUint32 iInd[KIndQueue];
	TUint32 iIndHead, iIndTail;
	TRequestStatus* iCmdStatus;
	TUint32 iPendingOid;
	TUint8 iCmd[KCmdMax + 4];
	TAny* iCmdOut;
	TInt iCmdOutLen;
	TBool iTransportOpen;
	TDfc iEventDfc;
	NTimer iConnectTimer;
	TDfc iConnectDfc;
	TUint8* iEvents;							// ring of { u16 (len | chan2<<15), bytes } from transport callback
	volatile TUint32 iEvHead, iEvTail;
	TUint8 iEvent[KEventMax];
	// scan state (wlanldd_fw.cpp)
	enum { KSeenMax = 64 };
	TBool iScanning, iScanDonePending;
	TUint16 iScanSyncId;
	TInt iScanSlot;								// this scan's entry in STotoroWlanStats::iScanLog (-1 none)
	TUint32 iScanBaseRes, iScanBaseDup;			// iScanResults / iScanDup when it started
	TUint32 iScanResults, iScanDropped, iScanDup, iScanStatus, iScanBadEvents;
	TInt iScanStartErr;
	TUint8 iScanSsid[32];
	TInt iScanSsidLen;
	TUint8 iSeen[KSeenMax][6];					// BSSIDs delivered in this scan
	TInt iSeenCount;
	TUint8 iFrame[KBufDataMax];				// one beacon being built
	TUint32 iBssVersion, iEventVersion;		// first seen: what the firmware really sends
	TInt iInitErr, iSetupErr;
	TUint32 iRxDeliveredCount;
	// Round 2: connect, link, keys, data path
	TBool iConnecting, iConnected, iUserDataEnabled;
	TUint8 iBssid[6];
	TUint32 iConnects, iDisconnects, iLinkUp, iKeysAdded;
	TInt32 iConnectStatus, iKeyErr;
	TUint32 iEapolTx, iEapolRx, iDataTx, iDataRx;
	TUint32 iLastEvType, iLastEvStatus, iLastEvReason;
public:
	void MaybeScanCompleted();
	void SyncStats();							// copy the counters into the variant's STotoroWlanStats
	// counters
	TUint32 iCommands, iIndications, iMgmtFrames, iScans, iEventsDropped, iEventsSeen;
	TUint32 iMgmtTxDropped, iDataTxDropped, iOidLogged;
	};

#endif
