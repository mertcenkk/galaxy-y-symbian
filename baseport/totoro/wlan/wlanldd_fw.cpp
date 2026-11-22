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

const TUint32 KWlcUp = 2, KWlcSetInfra = 20, KWlcScan = 50, KWlcSetPm = 86, KWlcSetScanChannelTime = 185;
const TUint32 KWlcSetScanUnassocTime = 187, KWlcSetScanPassiveTime = 258, KWlcGetVar = 262, KWlcSetVar = 263;
const TUint32 KEventScanComplete = 26, KEventEscanResult = 69;
const TUint32 KEscanPartial = 8, KEscanSuccess = 0, KEscanAbort = 4;
const TUint16 KEtherTypeBrcm = 0x886C;
// dhd's event mask (dhd_preinit_ioctls) plus SCAN_COMPLETE and ESCAN_RESULT: bytes 0..15, event i = bit i
static const TUint8 KEventMask[16] = { 0x6B, 0x1F, 0xBF, 0x04, 0x10, 0x40, 0x00, 0x00, 0x20, 0x00, 0x60, 0, 0, 0, 0, 0 };
// wl_bss_info v108/v109 offsets
const TInt KBiVersion = 0x00, KBiLength = 0x04, KBiBssid = 0x08, KBiBeaconPeriod = 0x0E, KBiCapability = 0x10;
const TInt KBiSsidLen = 0x12, KBiSsid = 0x13, KBiChanspec = 0x48, KBiRssi = 0x4E, KBiCtlCh = 0x58;
const TInt KBiIeOffset = 0x74, KBiIeLength = 0x78, KBiMinLen = 0x7C;
// the event frame after the BDC header: Ethernet header, bcmeth, wl_event_msg_t v2 (big-endian)
const TInt KEvEtherType = 12, KEvType = 28, KEvStatus = 32, KEvDataLen = 44, KEvData = 72, KEvVersion = 24;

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
	TUint8 buf[96];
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
	Kern::Printf("WLAN: scan %d done, status %d: %d results, %d duplicates, %d dropped", iScans, aStatus,
				 iScanResults, iScanDup, iScanDropped);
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

// One event frame (BDC header first). Only escan results and scan-complete are used in round 1.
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
	const TUint32 type = GetBe32(e + KEvType), status = GetBe32(e + KEvStatus);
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
				if (id == 3 && l == 1)
					haveDs = ETrue;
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
