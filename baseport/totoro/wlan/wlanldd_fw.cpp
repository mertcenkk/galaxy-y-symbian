// totoro (Samsung GT-S5360, symbian-s5360): wlanldd.ldd stand-in, the BCM4330 firmware side.
// Original code (MIT). Byte layouts and the engine's ordering rules: docs/drivers/bcm4330-scan.md (from Linux
// bcmdhd and the 5800 WlmServerSrv.dll); the CDC transport is the variant's (totoro_wifi.cpp).
//
// Scan: the Scan OID becomes an "escan" request; the command completes as soon as the firmware accepts it
// (the engine only starts listening after that). Each WLC_E_ESCAN_RESULT event (status PARTIAL) carries one
// wl_bss_info (v109), turned into an 802.11 probe response in a management RX buffer (type 2) with its RCPI.
// The final event (status SUCCESS / ABORT) ends the scan; indication 11 "scan completed" is sent only once
// the engine has re-armed its RX request after the last frames (an early 11 is dropped silently).

#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include <syborg.h>
#include "wlanldd.h"

const TUint32 KWlcUp = 2, KWlcSetInfra = 20, KWlcSetAuth = 22, KWlcSetSsid = 26, KWlcSetKey = 45;
const TUint32 KWlcScan = 50, KWlcDisassoc = 52, KWlcSetPm = 86, KWlcGetRssi = 127, KWlcSetWsec = 134;
const TUint32 KWlcSetWpaAuth = 165, KWlcSetScanChannelTime = 185, KWlcSetScanUnassocTime = 187;
const TUint32 KWlcSetScanPassiveTime = 258, KWlcGetVar = 262, KWlcSetVar = 263;
const TUint32 KEventSetSsid = 0, KEventDeauthInd = 6, KEventDisassocInd = 12, KEventLink = 16;
const TUint32 KEventTxFail = 20, KEventScanComplete = 26, KEventEscanResult = 69;
const TUint32 KEscanPartial = 8, KEscanSuccess = 0, KEscanAbort = 4;
const TUint16 KEtherTypeBrcm = 0x886C, KEtherTypeEapol = 0x888E;
// dhd's event mask (dhd_preinit_ioctls) plus SCAN_COMPLETE and ESCAN_RESULT: bytes 0..15, event i = bit i
static const TUint8 KEventMask[16] = { 0x6B, 0x1F, 0xBF, 0x04, 0x10, 0x40, 0x00, 0x00, 0x20, 0x00, 0x60, 0, 0, 0, 0, 0 };
// wl_bss_info v108/v109 offsets
const TInt KBiVersion = 0x00, KBiLength = 0x04, KBiBssid = 0x08, KBiBeaconPeriod = 0x0E, KBiCapability = 0x10;
const TInt KBiSsidLen = 0x12, KBiSsid = 0x13, KBiChanspec = 0x48, KBiRssi = 0x4E, KBiCtlCh = 0x58;
const TInt KBiIeOffset = 0x74, KBiIeLength = 0x78, KBiMinLen = 0x7C;
// the event frame after the BDC header: Ethernet header, bcmeth, wl_event_msg_t v2 (big-endian)
const TInt KEvEtherType = 12, KEvVersion = 24, KEvFlags = 26, KEvType = 28, KEvStatus = 32, KEvReason = 36;
const TInt KEvDataLen = 44, KEvData = 72;

static inline TUint32 GetBe32(const TUint8* p)
	{
	return ((TUint32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
	}

static inline TUint16 GetU16(const TUint8* p)
	{
	return (TUint16)(p[0] | (p[1] << 8));
	}

// SET "name" = aValue (iovar, WLC_SET_VAR)
static TInt SetVar(const char* aName, const TUint8* aValue, TInt aLen)
	{
	TUint8 buf[224];		// "wsec_key\0" + 164-byte wl_wsec_key_t = 173 bytes; "escan\0" + 100 = 106
	TInt n = 0;
	while (aName[n] && n < 40)
		{
		buf[n] = (TUint8)aName[n];
		++n;
		}
	buf[n++] = 0;
	if (n + aLen > (TInt)sizeof(buf))
		return KErrArgument;
	memcpy(buf + n, aValue, aLen);
	return TotoroWifiIoctl(KWlcSetVar, ETrue, buf, n + aLen, NULL, 0);
	}

void WlanReadAssocIe()
	{
	STotoroWlanStats& s = *TotoroWlanStats();
	static const char KName[] = "assoc_req_ies";
	static TUint8 out[256];		// SSID, rates, RSN, HT caps, WMM: ~100 bytes in practice; zero padded
	memclr(out, sizeof(out));
	const TInt r = TotoroWifiIoctl(KWlcGetVar, EFalse, (const TUint8*)KName, sizeof(KName), out, sizeof(out));
	s.iAssocIeErr = r < 0 ? r : 0;
	s.iAssocIeLen = 0;
	if (r < 0)
		return;
	for (TInt pos = 0; pos + 2 <= (TInt)sizeof(out); )
		{
		const TInt el = out[pos + 1];
		if (pos + 2 + el > (TInt)sizeof(out) || (out[pos] == 0 && el == 0 && pos > 0))
			break;
		const TUint8* p = out + pos;
		if (p[0] == 0x30 || (p[0] == 0xDD && el >= 4 && p[2] == 0x00 && p[3] == 0x50 && p[4] == 0xF2 && p[5] == 0x01))
			{
			const TInt n = 2 + el < (TInt)sizeof(s.iAssocIe) ? 2 + el : (TInt)sizeof(s.iAssocIe);
			memcpy(s.iAssocIe, p, n);
			s.iAssocIeLen = (TUint8)n;
			return;
			}
		pos += 2 + el;
		}
	s.iAssocIeErr = -100;		// no RSN/WPA element found in the request
	}

static TInt SetVarInt(const char* aName, TUint32 aValue)
	{
	TUint8 v[4];
	PutU32(v, aValue);
	return SetVar(aName, v, 4);
	}

static TInt SetIoctlInt(TUint32 aCmd, TUint32 aValue)
	{
	TUint8 v[4];
	PutU32(v, aValue);
	return TotoroWifiIoctl(aCmd, ETrue, v, 4, NULL, 0);
	}

// dhd_preinit_ioctls, the part a scan (and later a join) needs. Only WLC_UP is fatal.
TInt DWlanChannel::FirmwareSetup()
	{
	const TInt glom = SetVarInt("bus:txglom", 0);
	TUint8 mask[16];
	TInt ev = TotoroWifiIoctl(KWlcGetVar, EFalse, (const TUint8*)"event_msgs", 11, mask, sizeof(mask));
	if (ev >= 16)
		{
		for (TInt i = 0; i < 16; i++)
			mask[i] |= KEventMask[i];
		ev = SetVar("event_msgs", mask, 16);
		}
	const TInt t1 = SetIoctlInt(KWlcSetScanChannelTime, 40);
	const TInt t2 = SetIoctlInt(KWlcSetScanUnassocTime, 40);
	const TInt t3 = SetIoctlInt(KWlcSetScanPassiveTime, 130);
	const TInt up = SetIoctlInt(KWlcUp, 0);
	const TInt infra = SetIoctlInt(KWlcSetInfra, 1);
	const TInt pm = SetIoctlInt(KWlcSetPm, 0);
	const TInt roam = SetVarInt("roam_off", 1);		// the engine roams itself
	const TInt mpc = SetVarInt("mpc", 0);
	Kern::Printf("WLAN: fw set-up: txglom %d event_msgs %d scan times %d/%d/%d up %d infra %d pm %d roam_off %d mpc %d",
				 glom, ev, t1, t2, t3, up, infra, pm, roam, mpc);
	return up < 0 ? KErrGeneral : KErrNone;
	}

// Scan OID: +4 mode (0 active, 1 passive), +8 SSID {u32 len; u8[32]}, +0x30 channel set (byte 0 bit 0 = 2.4 GHz,
// bytes 1-2 = bitmap, bit n-1 = channel n)
TInt DWlanChannel::Scan()
	{
	++iScans;
	const TUint32 mode = GetU32(iCmd + 4);
	TUint32 ssidLen = GetU32(iCmd + 8);
	if (ssidLen > 32)
		ssidLen = 32;
	iScanSsidLen = (TInt)ssidLen;
	memcpy(iScanSsid, iCmd + 12, ssidLen);
	TUint16 channels[14];
	TInt nch = 0;
	const TUint8* set = iCmd + 0x30;
	if (set[0] & 1)
		{
		const TUint32 bits = set[1] | (set[2] << 8);
		for (TInt ch = 1; ch <= 14; ch++)
			if (bits & (1u << (ch - 1)))
				channels[nch++] = (TUint16)(0x2B00 | ch);	// 2.4 GHz, 20 MHz chanspec
		}
	// wl_escan_params_t: version, action, sync_id, then wl_scan_params_t (naturally aligned)
	TUint8 p[72 + 2 * 14];
	memclr(p, sizeof(p));
	if (++iScanSyncId == 0)
		++iScanSyncId;
	PutU32(p + 0, 1);								// ESCAN_REQ_VERSION
	p[4] = 1;										// WL_SCAN_ACTION_START
	p[6] = (TUint8)iScanSyncId;
	p[7] = (TUint8)(iScanSyncId >> 8);
	PutU32(p + 8, ssidLen);
	memcpy(p + 12, iScanSsid, ssidLen);
	memset(p + 0x2C, 0xFF, 6);						// any BSSID
	p[0x32] = 2;									// DOT11_BSSTYPE_ANY
	p[0x33] = mode == 1 ? 1 : 0;					// passive / active
	PutU32(p + 0x34, 0xFFFFFFFFu);					// nprobes, active, passive, home time: defaults
	PutU32(p + 0x38, 0xFFFFFFFFu);
	PutU32(p + 0x3C, 0xFFFFFFFFu);
	PutU32(p + 0x40, 0xFFFFFFFFu);
	PutU32(p + 0x44, (TUint32)nch);					// 0 = all channels
	for (TInt i = 0; i < nch; i++)
		{
		p[0x48 + 2 * i] = (TUint8)channels[i];
		p[0x49 + 2 * i] = (TUint8)(channels[i] >> 8);
		}
	iSeenCount = 0;
	iScanDonePending = EFalse;
	iScanning = ETrue;
	{
	STotoroWlanStats& st = *TotoroWlanStats();
	iScanSlot = (TInt)(st.iScanLogPos++ % KWlanScanLog);
	STotoroWlanStats::SScan& sl = st.iScanLog[iScanSlot];
	memcpy(sl.iRaw, iCmd + 4, 8);
	memcpy(sl.iRaw + 8, iCmd + 0x30, 8);
	sl.iNch = (TUint8)nch;
	sl.iResults = sl.iDup = sl.iCh = sl.iRcpi = sl.iIeFlags = 0;
	sl.iCap = sl.iIeLen = sl.iFrameLen = 0;
	sl.iStatus = -1;
	iScanBaseRes = iScanResults;
	iScanBaseDup = iScanDup;
	}
	iScanStartErr = SetVar("escan", p, 72 + 2 * nch);
	Kern::Printf("WLAN: scan %d: mode %d, ssid len %d, %d channels: escan %d", iScans, mode, ssidLen, nch,
				 iScanStartErr);
	if (iScanStartErr < 0)
		{
		iScanning = EFalse;
		return KErrGeneral;
		}
	return KErrNone;
	}

// StopScan (roam scans only): abort the escan; the scan completes with indication 11 as usual
TInt DWlanChannel::StopScan()
	{
	if (iScanning)
		{
		TUint8 p[66];								// wl_scan_params_t with channel_num 1, channel 0xFFFF = abort
		memclr(p, sizeof(p));
		memset(p + 36, 0xFF, 6);
		p[42] = 2;
		PutU32(p + 44, 0xFFFFFFFFu);
		PutU32(p + 48, 0xFFFFFFFFu);
		PutU32(p + 52, 0xFFFFFFFFu);
		PutU32(p + 56, 0xFFFFFFFFu);
		PutU32(p + 60, 1);
		p[64] = p[65] = 0xFF;
		TotoroWifiIoctl(KWlcScan, ETrue, p, sizeof(p), NULL, 0);
		ScanDone(KEscanAbort);
		}
	return KErrNone;
	}

void DWlanChannel::ScanDone(TUint32 aStatus)
	{
	if (!iScanning)
		return;
	iScanning = EFalse;
	iScanStatus = aStatus;
	iScanDonePending = ETrue;
	if (iScanSlot >= 0)
		{
		STotoroWlanStats::SScan& sl = TotoroWlanStats()->iScanLog[iScanSlot];
		sl.iResults = (TUint8)(iScanResults - iScanBaseRes);
		sl.iDup = (TUint8)(iScanDup - iScanBaseDup);
		sl.iStatus = (TInt32)aStatus;
		iScanSlot = -1;
		}
	Kern::Printf("WLAN: scan %d done, status %d: %d results, %d duplicates, %d dropped", iScans, aStatus,
				 iScanResults, iScanDup, iScanDropped);
	RxTryComplete();
	MaybeScanCompleted();
	}

// Indication 11 only when the engine is waiting for frames again and nothing is left to give it
void DWlanChannel::MaybeScanCompleted()
	{
	if (iScanDonePending && iRxStatus && iRxReadyCount == 0)
		{
		iScanDonePending = EFalse;
		Indicate(KIndScanCompleted);
		}
	}

// ---- Round 2: Connect, Disconnect, AddCipherKey, GetLastRcpi, DataRx ------------------------------

// Parse RSN (0x30) or WPA1 (0xDD 00:50:F2:01) IE from Connect OID to set BCM4330 wsec & wpa_auth.
static void ParseSecurityIe(const TUint8* aIe, TInt aLen, TUint32& aWsec, TUint32& aWpaAuth)
	{
	TInt pos = 0;
	while (pos + 2 <= aLen)
		{
		const TUint8 id = aIe[pos], el = aIe[pos + 1];
		if (pos + 2 + el > aLen)
			break;
		const TUint8* p = aIe + pos + 2;
		if (id == 0x30 && el >= 8)								// RSN IE (WPA2)
			{
			TUint32 wsec = 0;
			const TUint8 grp = p[5];
			if (grp == 2) wsec |= 2;							// TKIP
			else if (grp == 4) wsec |= 4;						// AES-CCMP
			TInt off = 6;
			if (off + 2 <= el)
				{
				const TUint16 pwc = GetU16(p + off);
				off += 2;
				for (TUint16 i = 0; i < pwc && off + 4 <= el; i++, off += 4)
					{
					if (p[off + 3] == 2) wsec |= 2;
					else if (p[off + 3] == 4) wsec |= 4;
					}
				}
			TUint32 auth = 0x0080;								// WPA2_AUTH_PSK
			if (off + 2 <= el)
				{
				const TUint16 akmc = GetU16(p + off);
				off += 2;
				for (TUint16 i = 0; i < akmc && off + 4 <= el; i++, off += 4)
					{
					if (p[off + 3] == 1) auth = 0x0040;			// WPA2_AUTH_UNSPECIFIED (802.1X)
					else if (p[off + 3] == 2) auth = 0x0080;	// WPA2_AUTH_PSK
					}
				}
			aWsec = wsec ? wsec : 4;
			aWpaAuth = auth;
			return;
			}
		if (id == 0xDD && el >= 12 && p[0] == 0x00 && p[1] == 0x50 && p[2] == 0xF2 && p[3] == 0x01)
			{
			TUint32 wsec = 0;
			const TUint8 grp = p[9];
			if (grp == 2) wsec |= 2;
			else if (grp == 4) wsec |= 4;
			TInt off = 10;
			if (off + 2 <= el)
				{
				const TUint16 pwc = GetU16(p + off);
				off += 2;
				for (TUint16 i = 0; i < pwc && off + 4 <= el; i++, off += 4)
					{
					if (p[off + 3] == 2) wsec |= 2;
					else if (p[off + 3] == 4) wsec |= 4;
					}
				}
			TUint32 auth = 0x0004;								// WPA_AUTH_PSK
			if (off + 2 <= el)
				{
				const TUint16 akmc = GetU16(p + off);
				off += 2;
				for (TUint16 i = 0; i < akmc && off + 4 <= el; i++, off += 4)
					{
					if (p[off + 3] == 1) auth = 0x0002;			// WPA_AUTH_UNSPECIFIED
					else if (p[off + 3] == 2) auth = 0x0004;	// WPA_AUTH_PSK
					}
				}
			aWsec = wsec ? wsec : 2;
			aWpaAuth = auth;
			return;
			}
		pos += 2 + el;
		}
	}

// KOidConnect (0x0C000000): +4 SSID {u32 len, u8[32]}, +0x28 BSSID[6], +0x30 auth, +0x34 enc,
// +0x44 ieData ptr, +0x48 ieDataLen (u16). Completes asynchronously on WLC_E_SET_SSID (or 10 s timeout).
TInt DWlanChannel::Connect()
	{
	++iConnects;
	++TotoroWlanStats()->iConnects;
	TUint32 ssidLen = GetU32(iCmd + 4);
	if (ssidLen > 32)
		ssidLen = 32;
	const TUint8* ssid = iCmd + 8;
	memcpy(iBssid, iCmd + 0x28, 6);
	const TUint32 authAlgo = GetU32(iCmd + 0x30);
	const TUint32 encStatus = GetU32(iCmd + 0x34);
	const TLinAddr iePtr = GetU32(iCmd + 0x44);
	const TUint16 ieLen = GetU16(iCmd + 0x48);

	TUint32 wsec = 0, wpaAuth = 0;
	TUint8 ieBuf[128];
	TInt ieN = 0;
	if (iePtr && ieLen > 0)
		{
		const TInt n = ieLen < (TInt)sizeof(ieBuf) ? (TInt)ieLen : (TInt)sizeof(ieBuf);
		if (Kern::ThreadRawRead(iClient, (const TAny*)iePtr, ieBuf, n) == KErrNone)
			{
			ieN = n;
			ParseSecurityIe(ieBuf, n, wsec, wpaAuth);
			}
		}
	if (!wpaAuth && encStatus != 0)
		wsec = 1;												// WEP
	STotoroWlanStats& cs = *TotoroWlanStats();
	cs.iConnInfo = ((authAlgo & 0xFF) << 24) | ((encStatus & 0xFF) << 16) | ((wsec & 0xFF) << 8) | (wpaAuth & 0xFF);
	cs.iConnIeLen = ieLen;
	cs.iConnSsidLen = (TUint8)ssidLen;
	memcpy(cs.iConnSsid, ssid, ssidLen);
	cs.iConnIeCopied = (TUint8)(ieN < (TInt)sizeof(cs.iConnIe) ? ieN : (TInt)sizeof(cs.iConnIe));
	memcpy(cs.iConnIe, ieBuf, cs.iConnIeCopied);
	cs.iEapolM1Len = cs.iEapolM2Len = 0;
	cs.iAssocIeLen = 0;
	cs.iAssocIeErr = 1;
	cs.iWpaIeErr = 1;

	iConnected = EFalse;
	iUserDataEnabled = EFalse;
	SetVarInt("sup_wpa", 0);									// Symbian's Eapol.dll runs the 4-way handshake
	SetIoctlInt(KWlcSetAuth, authAlgo == 1 ? 1 : 0);
	SetIoctlInt(KWlcSetWsec, wsec);
	SetIoctlInt(KWlcSetWpaAuth, wpaAuth);
	// The association request must carry the same RSN/WPA IE that Eapol.dll puts in message 2: an AP that
	// compares them deauths with reason 2 when they differ (hostapd: "WPA IE in msg 2/4 differs from the one in
	// (Re)AssocReq"). With sup_wpa 0 the firmware builds its own unless the host gives it one, as wpa_supplicant
	// does through bcmdhd (wl_iw_set_wpaie: iovar "wpaie" = the IE, before the join). The engine's ieData may
	// hold more than one IE: take the RSN (0x30) or WPA (0xDD 00 50 F2 01) element.
	if (wpaAuth && BoardConfigIntValue("wifi.wpaie", 1))
		{
		for (TInt pos = 0; pos + 2 <= ieN; )
			{
			const TInt el = ieBuf[pos + 1];
			if (pos + 2 + el > ieN)
				break;
			const TUint8* p = ieBuf + pos;
			if (p[0] == 0x30 || (p[0] == 0xDD && el >= 4 && p[2] == 0x00 && p[3] == 0x50 && p[4] == 0xF2 && p[5] == 0x01))
				{
				cs.iWpaIeErr = SetVar("wpaie", p, 2 + el);
				break;
				}
			pos += 2 + el;
			}
		}

	// wl_join_params_t: wlc_ssid_t (36) + wl_join_assoc_params_t (bssid[6], pad[2], chanspec_num(4)) = 48
	TUint8 jp[48];
	memclr(jp, sizeof(jp));
	PutU32(jp + 0, ssidLen);
	memcpy(jp + 4, ssid, ssidLen);
	memcpy(jp + 36, iBssid, 6);
	const TInt r = TotoroWifiIoctl(KWlcSetSsid, ETrue, jp, sizeof(jp), NULL, 0);
	cs.iAssocPending = wpaAuth ? 1 : 0;		// read back "assoc_req_ies" after the first EAPOL TX
	Kern::Printf("WLAN: connect ssid len %d bssid %02x:%02x:%02x:%02x:%02x:%02x wsec %x wpa %x ie %d wpaie %d -> %d",
				 ssidLen, iBssid[0], iBssid[1], iBssid[2], iBssid[3], iBssid[4], iBssid[5], wsec, wpaAuth, ieLen,
				 cs.iWpaIeErr, r);
	if (r < 0)
		{
		iConnectStatus = r;
		TotoroWlanStats()->iConnectStatus = r;
		return KErrGeneral;
		}
	iConnecting = ETrue;
	iConnectTimer.OneShot(NKern::TimerTicks(10000), EFalse);
	return KCmdPending;
	}

void DWlanChannel::ConnectDone(TInt aReason, TInt32 aStatus)
	{
	if (!iConnecting)
		return;
	iConnectTimer.Cancel();
	iConnecting = EFalse;
	iConnectStatus = aStatus;
	TotoroWlanStats()->iConnectStatus = aStatus;
	iConnected = (aReason == KErrNone);
	Kern::Printf("WLAN: connect done: reason %d status %d", aReason, aStatus);
	CmdFinish(iPendingOid, aReason);
	}

TInt DWlanChannel::Disconnect()
	{
	++iDisconnects;
	++TotoroWlanStats()->iDisconnects;
	iConnectTimer.Cancel();
	iConnectDfc.Cancel();
	iConnecting = EFalse;
	iConnected = EFalse;
	iUserDataEnabled = EFalse;
	iLinkUp = 0;
	TotoroWlanStats()->iLinkUp = 0;
	TotoroWlanStats()->iUserDataEnabled = 0;
	TotoroWifiIoctl(KWlcDisassoc, ETrue, NULL, 0, NULL, 0);
	return KErrNone;
	}

// KOidAddCipherKey (0x0C00000C): +4 cipher (0 TKIP, 1 CCMP, 2 WEP), +8 idx (u8), +9 key[32],
// +0x2c len (u32), +0x30 mac[6], +0x38 default (u32) -> 164-byte wl_wsec_key_t via "wsec_key".
TInt DWlanChannel::AddCipherKey()
	{
	const TUint32 cipher = GetU32(iCmd + 4);
	const TUint8 idx = iCmd[8];
	TUint32 keyLen = GetU32(iCmd + 0x2c);
	if (keyLen > 32)
		keyLen = 32;
	const TUint8* mac = iCmd + 0x30;
	const TUint32 isDef = GetU32(iCmd + 0x38);
	TBool isBcast = ETrue;
	for (TInt i = 0; i < 6; i++)
		if (mac[i] != 0xFF)
			isBcast = EFalse;

	TUint8 k[164];
	memclr(k, sizeof(k));
	PutU32(k + 0x00, idx);										// index
	PutU32(k + 0x04, keyLen);									// len
	memcpy(k + 0x08, iCmd + 9, keyLen);							// data[32]
	TUint32 algo = 0;
	if (cipher == 1 || keyLen == 16)
		algo = 4;												// CRYPTO_ALGO_AES_CCM
	else if (cipher == 0 || keyLen == 32)
		algo = 2;												// CRYPTO_ALGO_TKIP
	else if (keyLen == 5)
		algo = 1;												// CRYPTO_ALGO_WEP1
	else if (keyLen == 13)
		algo = 3;												// CRYPTO_ALGO_WEP128
	PutU32(k + 0x70, algo);										// algo
	if (isBcast || isDef)
		PutU32(k + 0x74, 2);									// WL_PRIMARY_KEY
	if (!isBcast)
		memcpy(k + 0x9C, mac, 6);								// ea (zeros for group key)

	const TInt r = SetVar("wsec_key", k, sizeof(k));
	{
	STotoroWlanStats& ks = *TotoroWlanStats();
	if (ks.iKeysAdded < 2)
		{
		STotoroWlanStats::SKey& kl = ks.iKeyLog[ks.iKeysAdded];
		kl.iCipher = cipher;
		kl.iIdx = idx;
		kl.iLen = GetU32(iCmd + 0x2c);
		memcpy(kl.iMac, mac, 6);
		kl.iDefault = isDef;
		kl.iAlgo = algo;
		kl.iResult = r;
		kl.iNonZero = 0;
		for (TInt i = 0; i < 0x3c - 8; i++)
			if (iCmd[8 + i])
				kl.iNonZero |= (TUint64)1 << i;
		}
	}
	++iKeysAdded;
	iKeyErr = r;
	++TotoroWlanStats()->iKeysAdded;
	TotoroWlanStats()->iKeyErr = r;
	Kern::Printf("WLAN: add key idx %d len %d cipher %d algo %d bcast %d -> %d", idx, keyLen, cipher, algo, isBcast, r);
	return r < 0 ? KErrGeneral : KErrNone;
	}

TInt DWlanChannel::GetLastRcpi()
	{
	TUint32 rcpi = 0;
	if (iConnected)
		{
		TUint8 in[12], out[12];
		memclr(in, sizeof(in));
		memcpy(in + 4, iBssid, 6);
		if (TotoroWifiIoctl(KWlcGetRssi, EFalse, in, sizeof(in), out, sizeof(out)) >= 4)
			{
			const TInt32 rssi = (TInt32)GetU32(out);
			STotoroWlanStats& s = *TotoroWlanStats();
			if (rssi < 0)						// 0: no beacon measured yet (right after the join)
				{
				if (!s.iRssiReads++ || rssi < s.iRssiMin)
					s.iRssiMin = rssi;
				if (s.iRssiReads == 1 || rssi > s.iRssiMax)
					s.iRssiMax = rssi;
				s.iRssiLast = rssi;
				}
			TInt v = 2 * (rssi + 110);
			if (v < 0) v = 0;
			if (v > 220) v = 220;
			rcpi = (TUint32)v;
			}
		}
	return CmdOutput(&rcpi, sizeof(rcpi));
	}

// Incoming SDPCM channel 2 frame (BDC v2 header + Ethernet II frame): EAPOL -> unit 1, data -> unit 0
void DWlanChannel::DataRx(const TUint8* aData, TInt aLen)
	{
	if (aLen < 4 || (aData[0] >> 4) != 2)
		return;
	const TInt skip = 4 + 4 * aData[3];
	const TUint32 up = aData[1] & 7;
	const TUint8* eth = aData + skip;
	const TInt ethLen = aLen - skip;
	if (ethLen < 14 || ethLen > KBufDataMax)
		return;
	const TUint16 etype = (TUint16)((eth[12] << 8) | eth[13]);
	if (etype == KEtherTypeEapol)
		{
		++iEapolRx;
		STotoroWlanStats& s = *TotoroWlanStats();
		++s.iEapolRx;
		if (iRxStatus)
			++s.iEapolRxArm;
		if (!s.iEapolRx0Len)
			{
			s.iEapolRx0Len = (TUint16)ethLen;
			const TInt n = ethLen < 32 ? ethLen : 32;
			memcpy(s.iEapolRx0, eth, n);
			if (ethLen >= 32)
				memcpy(s.iEapolRx0Tail, eth + ethLen - 32, 32);
			}
		// the connect's first message 1: EAPOL-Key (type 3) with Key Ack (0x0080) and no Key MIC (0x0100)
		if (!s.iEapolM1Len && ethLen >= 21 && eth[15] == 3)
			{
			const TUint16 info = (TUint16)((eth[19] << 8) | eth[20]);
			if ((info & 0x0080) && !(info & 0x0100))
				{
				const TInt n = ethLen < (TInt)sizeof(s.iEapolM1) ? ethLen : (TInt)sizeof(s.iEapolM1);
				memcpy(s.iEapolM1, eth, n);
				s.iEapolM1Len = (TUint16)ethLen;
				}
			}
		if (RxQueue(KFrameEthernet, eth, ethLen, up, 0))
			++s.iEapolRxOk;
		}
	else if (iUserDataEnabled)
		{
		++iDataRx;
		++TotoroWlanStats()->iDataRx;
		DeliverDataRx(eth, ethLen, up);
		}
	}

// One event frame (BDC header first).
void DWlanChannel::Event(const TUint8* aData, TInt aLen)
	{
	++iEventsSeen;
	if (aLen < 4 || (aData[0] >> 4) != 2)			// BDC protocol version 2
		{
		++iScanBadEvents;
		return;
		}
	const TInt skip = 4 + 4 * aData[3];
	const TUint8* e = aData + skip;
	const TInt n = aLen - skip;
	if (n < KEvData || ((e[KEvEtherType] << 8) | e[KEvEtherType + 1]) != KEtherTypeBrcm)
		{
		++iScanBadEvents;
		return;
		}
	if (!iEventVersion)
		iEventVersion = (e[KEvVersion] << 8) | e[KEvVersion + 1];
	const TUint16 flags = (TUint16)((e[KEvFlags] << 8) | e[KEvFlags + 1]);
	const TUint32 type = GetBe32(e + KEvType), status = GetBe32(e + KEvStatus), reason = GetBe32(e + KEvReason);
	TUint32 dlen = GetBe32(e + KEvDataLen);
	if (dlen > (TUint32)(n - KEvData))
		dlen = (TUint32)(n - KEvData);
	const TUint8* d = e + KEvData;
	if (type == KEventEscanResult)
		{
		if (status == KEscanPartial)
			{
			// wl_escan_result_t: buflen, version, sync_id, bss_count, then wl_bss_info
			if (dlen >= 12 + (TUint32)KBiMinLen && GetU16(d + 8) == iScanSyncId && iScanning)
				ScanResult(d + 12, (TInt)dlen - 12);
			}
		else if (iScanning)
			ScanDone(status);						// SUCCESS, ABORT or an error status: the scan is over
		}
	else if (type == KEventScanComplete && iScanning)
		ScanDone(status);
	else if (type == KEventTxFail)
		++TotoroWlanStats()->iTxFail;			// a frame the AP never acked: counted, not logged
	else
		{
		STotoroWlanStats& s = *TotoroWlanStats();
		s.iEvLog[s.iEvLogPos++ % 8] = ((type & 0xFF) << 24) | (((TUint32)flags & 0xF) << 20) |
									  ((status & 0xFF) << 12) | (reason & 0xFFF);
		if (type == KEventSetSsid && iConnecting)
			ConnectDone(status == 0 ? KErrNone : (status == 3 ? KErrNotFound : KErrGeneral), (TInt32)status);
		else if (type == KEventLink)
			{
			iLinkUp = (flags & 1) ? 1 : 0;
			s.iLinkUp = iLinkUp;
			if (!(flags & 1) && iConnected)
				{
				iConnected = EFalse;
				iUserDataEnabled = EFalse;
				s.iUserDataEnabled = 0;
				Indicate(KIndMediaDisconnect);
				}
			}
		else if (type == KEventDeauthInd || type == KEventDisassocInd)
			{
			if (iConnecting)
				ConnectDone(KErrGeneral, (TInt32)reason);
			else if (iConnected)
				{
				iConnected = EFalse;
				iUserDataEnabled = EFalse;
				s.iUserDataEnabled = 0;
				Indicate(KIndMediaDisconnect);
				}
			}
		}
	}

// One wl_bss_info -> an 802.11 probe response frame in a management RX buffer
TBool DWlanChannel::ScanResult(const TUint8* aBss, TInt aLen)
	{
	if (!iBssVersion)
		iBssVersion = GetU32(aBss + KBiVersion);
	const TUint32 biLen = GetU32(aBss + KBiLength);
	if (biLen < (TUint32)KBiMinLen || biLen > (TUint32)aLen)
		{
		++iScanBadEvents;
		return EFalse;
		}
	const TUint8* bssid = aBss + KBiBssid;
	for (TInt i = 0; i < iSeenCount; i++)			// the firmware repeats a BSS: keep the first
		if (!memcompare(iSeen[i], 6, bssid, 6))
			{
			++iScanDup;
			return EFalse;
			}
	TUint8 ch = aBss[KBiCtlCh];
	if (!ch)
		ch = aBss[KBiChanspec];
	const TInt rssi = (TInt16)GetU16(aBss + KBiRssi);
	TInt rcpi = 2 * (rssi + 110);
	if (rcpi < 0)
		rcpi = 0;
	if (rcpi > 220)
		rcpi = 220;

	// 802.11 header: probe response, DA broadcast, SA = BSSID = addr3; then timestamp, interval, capability
	TUint8* f = iFrame;
	TInt len = 0;
	f[len++] = 0x50;
	f[len++] = 0x00;
	f[len++] = 0;
	f[len++] = 0;
	memset(f + len, 0xFF, 6);
	len += 6;
	memcpy(f + len, bssid, 6);
	len += 6;
	memcpy(f + len, bssid, 6);
	len += 6;
	f[len++] = 0;
	f[len++] = 0;
	memclr(f + len, 8);
	len += 8;
	f[len++] = aBss[KBiBeaconPeriod];
	f[len++] = aBss[KBiBeaconPeriod + 1];
	f[len++] = aBss[KBiCapability];
	f[len++] = aBss[KBiCapability + 1];
	// our own SSID IE first (from bss_info; a hidden network in a directed scan gets the asked-for SSID)
	TInt ssidLen = aBss[KBiSsidLen];
	const TUint8* ssid = aBss + KBiSsid;
	if (ssidLen > 32)
		ssidLen = 32;
	if (ssidLen == 0 && iScanSsidLen > 0)
		{
		ssidLen = iScanSsidLen;
		ssid = iScanSsid;
		}
	f[len++] = 0;
	f[len++] = (TUint8)ssidLen;
	memcpy(f + len, ssid, ssidLen);
	len += ssidLen;
	// the firmware's IEs, except its SSID IE; stop at the first malformed one (the engine would)
	const TUint32 ieOff = GetU16(aBss + KBiIeOffset), ieLen = GetU32(aBss + KBiIeLength);
	TBool haveDs = EFalse;
	TUint8 ieFlags = 0;
	if (ieOff >= (TUint32)KBiMinLen && ieOff + ieLen <= biLen)
		{
		const TUint8* ie = aBss + ieOff;
		for (TUint32 o = 0; o + 2 <= ieLen; )
			{
			const TUint32 id = ie[o], l = ie[o + 1];
			if (o + 2 + l > ieLen || len + 2 + (TInt)l > KBufDataMax - 3)
				break;
			if (id != 0)
				{
				if (id == 1)
					ieFlags |= 4;
				else if (id == 3 && l == 1)
					{
					haveDs = ETrue;
					ieFlags |= 8;
					}
				else if (id == 0x30)
					{
					ieFlags |= 1;
					if (iScanSsidLen > 0 && iScanResults == iScanBaseRes)
						{
						STotoroWlanStats& st = *TotoroWlanStats();
						const TInt n = (TInt)(2 + l) > 32 ? 32 : (TInt)(2 + l);
						memcpy(st.iDirRsn, ie + o, n);
						st.iDirRsnLen = (TUint8)n;
						}
					}
				else if (id == 0xDD && l >= 4 && ie[o + 2] == 0x00 && ie[o + 3] == 0x50 && ie[o + 4] == 0xF2 &&
						 ie[o + 5] == 0x01)
					ieFlags |= 2;
				memcpy(f + len, ie + o, 2 + l);
				len += 2 + (TInt)l;
				}
			o += 2 + l;
			}
		}
	if (!haveDs)									// the engine's only source for the channel
		{
		f[len++] = 3;
		f[len++] = 1;
		f[len++] = ch;
		}
	if (iScanSlot >= 0 && iScanResults == iScanBaseRes)
		{
		STotoroWlanStats::SScan& sl = TotoroWlanStats()->iScanLog[iScanSlot];
		sl.iCh = ch;
		sl.iRcpi = (TUint8)rcpi;
		sl.iIeFlags = ieFlags;
		sl.iCap = GetU16(aBss + KBiCapability);
		sl.iIeLen = (TUint16)(ieLen > 0xFFFF ? 0xFFFF : ieLen);
		sl.iFrameLen = (TUint16)len;
		}
	if (!RxQueue(KFrameDot11, f, len, 0, (TUint32)rcpi))
		{
		++iScanDropped;
		return EFalse;
		}
	if (iSeenCount < KSeenMax)
		memcpy(iSeen[iSeenCount++], bssid, 6);
	++iScanResults;
	++iMgmtFrames;
	return ETrue;
	}
