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
* Accenture Ltd - Syborg framebuffer improvements, now auto determines frame size from board model, performance and memory improvements
*
* Description: Minimalistic frame buffer driver
*
*/

#include <syborg_priv.h>
#include "syborg_fb.h"
#include "lcd_filter.h"
#include <kernel/cache.h>


TPhysAddr Syborg::VideoRamPhys;
TPhysAddr Syborg::VideoRamPhysSecure;		// Secure display memory

TPhysAddr TSyborg::VideoRamPhys()
{
  __KTRACE_OPT(KEXTENSION,Kern::Printf("TSyborg::VideoRamPhys: VideoRamPhys=0x%x", Syborg::VideoRamPhys));
  return Syborg::VideoRamPhys;
}

TPhysAddr TSyborg::VideoRamPhysSecure()
{
  return Syborg::VideoRamPhysSecure;
}

LOCAL_C TInt DoHalFunction(TAny* aPtr, TInt aFunction, TAny* a1, TAny* a2)
{
  DLcdPowerHandler* pH=(DLcdPowerHandler*)aPtr;
  return pH->HalFunction(aFunction,a1,a2);
}

static void rxMsg(TAny* aPtr)
{
  DLcdPowerHandler& h=*(DLcdPowerHandler*)aPtr;
  TMessageBase* pM = h.iMsgQ.iMessage;
  if(pM)
	h.HandleMsg(pM);
}

static void power_up_dfc(TAny* aPtr)
{
  ((DLcdPowerHandler*)aPtr)->PowerUpDfc();
}

#ifdef SYBORG_FB_N95
// N95 hybrid diagnostic (docs/hacks.md H-lcd-alwayson): every 60 s hash the frame buffer and log it,
// to tell "nothing draws into the frame buffer" apart from "QEMU does not show it".
static TUint32* FbProbeAddr;
static TInt FbProbeWords;
static void FbProbeDfcFn(TAny*);
static void FbProbeTimerFn(TAny*);
static TDfc* FbProbeDfc;
static NTimer* FbProbeTimer;
static void FbProbeTimerFn(TAny*) { FbProbeDfc->Add(); }
static void FbProbeDfcFn(TAny*)
{
  TUint32* f = FbProbeAddr;
  TUint32 sum = 0, first = f[320], diff = 0;
  for (TInt i = 320; i < FbProbeWords; i += 3)
	{ sum = sum * 31 + f[i]; if (f[i] != first) ++diff; }
  Kern::Printf("SYBLCD: fb probe hash %08x diff %d px(0,1)=%08x px(120,160)=%08x px(10,300)=%08x",
	sum, diff, first, f[160 * 320 + 120], f[300 * 320 + 10]);
  FbProbeTimer->OneShot(NKern::TimerTicks(60000));
}
static void FbProbeStart(TUint32* aAddr, TInt aWords)
{
  FbProbeAddr = aAddr; FbProbeWords = aWords;
  FbProbeDfc = new TDfc(FbProbeDfcFn, NULL, Kern::DfcQue0(), 7);
  FbProbeTimer = new NTimer(FbProbeTimerFn, NULL);
  if (FbProbeDfc && FbProbeTimer)
	FbProbeTimer->OneShot(NKern::TimerTicks(60000));
}
#endif

#ifdef SYBORG_FB_N95
// ---------------------------------------------------------------------------
// totoro + 5800 (E6d): the HAL screen is the phone's (board config lcd.width x
// lcd.height, 360x640), natively landscape as on the 5800/N95: HAL reports 640x360
// with 2560-byte lines and qembian's d_display tells the "display controller" how
// to turn the picture through the ORIENTATION register of its fb page (KHwBaseClcd,
// a scratch page on totoro), as QEMU's syborg-fb does (syborg_fb.c: quarter turns
// clockwise from memory to screen). We draw the turned screen on the 240x320 panel: 1:1
// when the screen is 240x320 (tools/totoro/qvgafill.py), else scaled (BuildMaps).
// d_display's VSYNC (FB_INT_CAUSE bit 0, EIntFb) is a 60 Hz timer while it asks for it.
// ---------------------------------------------------------------------------
static TInt ScreenW = 360, ScreenH = 640;
static TBool SleepEnabled = ETrue;		// board config lcd.sleep (default 1)
// 20..24: WSERV's dirty box (qembian d_display, tools/totoro/qembian-patches/d_display-dirty-totoro.patch):
// 20 = 1 when set, 21..24 = x0, y0, x1, y1 (exclusive) in portrait screen coordinates
enum { KFbRegDirty = 20, KFbRegDirtyX0, KFbRegDirtyY0, KFbRegDirtyX1, KFbRegDirtyY1, KFbRegUpdates };	// 25: WSERV update count
enum { KFbRegOrientation = 4, KFbRegIntMask = 6, KFbRegIntCause = 7, KFbRegPartialMode = 16,
	   KFbRegFrameCount = 17, KFbRegRefreshRate = 18 };
const TInt KVsyncHz = 60;
static inline TUint32 FbReg(TInt aReg) { return *(volatile TUint32*)(KHwBaseClcd + 4 * aReg); }
static inline void SetFbReg(TInt aReg, TUint32 aValue) { *(volatile TUint32*)(KHwBaseClcd + 4 * aReg) = aValue; }
static NTimer* VsyncTimer;
static TInt VsyncTicks;

static void VsyncTimerFn(TAny*)			// timer IDFC
{
  SetFbReg(KFbRegFrameCount, FbReg(KFbRegFrameCount) + 1);
  if (FbReg(KFbRegIntMask) & 1)
	{
	  SetFbReg(KFbRegIntCause, FbReg(KFbRegIntCause) | 1);
	  TotoroVirtualIrq(EIntFb, 2);
	}
  VsyncTimer->Again(VsyncTicks);
}

static void VsyncStart()
{
  SetFbReg(KFbRegRefreshRate, KVsyncHz);
  VsyncTicks = NKern::TimerTicks(1000 / KVsyncHz);
  if (VsyncTicks < 1)
	VsyncTicks = 1;
  VsyncTimer = new NTimer(VsyncTimerFn, NULL);
  if (VsyncTimer)
	VsyncTimer->OneShot(VsyncTicks);
}
#endif

void power_down_dfc(TAny* aPtr)
{
  ((DLcdPowerHandler*)aPtr)->PowerDownDfc();
}

void DLcdPowerHandler::DisplayOn()
{ 
  PowerUpLcd(iSecureDisplay);
  iDisplayOn = ETrue;
}

void DLcdPowerHandler::DisplayOff()
{
#ifdef SYBORG_FB_N95
  if (!SleepEnabled)
	{
	  Kern::Printf("SYBLCD: display off requested (ignored)");
	  iDisplayOn = EFalse;
	  return;
	}
  Kern::Printf("totoro LCD: display off");
#endif
  PowerDownLcd();
  iDisplayOn = EFalse;
}

void DLcdPowerHandler::SwitchDisplay(TBool aSecure)
 {
#ifdef SYBORG_FB_N95
   Kern::Printf("SYBLCD: switch display secure=%d (was %d)", aSecure, iSecureDisplay);
#endif
   if(aSecure)
	 {
	   if(!iSecureDisplay)
		 {
		   DisplayOff();
		   iSecureDisplay = ETrue;
		   DisplayOn();
		 }
	 }
   else
	 {
	   if(iSecureDisplay)
		 {
		   DisplayOff();
		   iSecureDisplay = EFalse;
		   DisplayOn();
		 }
	 }
 }

void DLcdPowerHandler::PowerUpDfc()
{
  DisplayOn();
  PowerUpDone();
}

void DLcdPowerHandler::PowerDownDfc()
{
  DisplayOff();
  PowerDownDone();
}

void DLcdPowerHandler::PowerDown(TPowerState)
{
  iPowerDownDfc.Enque();
}

void DLcdPowerHandler::PowerUp()
{
  iPowerUpDfc.Enque();
}

// ---------------------------------------------------------------------------
// totoro: BCM21553 LCDC is a DBI command/data FIFO into the panel's own GRAM
// (drivers/video/broadcom/dss/bcm215xx/reg_lcdc.h). The bootloader (or Linux,
// under kexec) has initialised the panel; we only push pixels, as the stub's
// verified bcm_lcdc_test_bars() does. ILI9341/S6D04H0 DCS commands.
// ---------------------------------------------------------------------------
const TUint KHoLcdcCmdr		= 0x00;
const TUint KHoLcdcDatr		= 0x04;
const TUint KHoLcdcCr		= 0x18;
const TUint KHoLcdcStatus	= 0x1C;
const TUint32 KLcdcCrUnpacked888	= 1u << 7;
const TUint32 KLcdcStatusFifoEmpty	= 1u << 31;
const TUint32 KLcdcStatusFifoFull	= 1u << 30;
const TUint32 KLcdcStatusFifoHalf	= 1u << 29;		// REG_LCDC_STATUS_FIFO_HALF
const TInt KLcdcBurst			= 8;			// words written per FIFO check (240 = 30 x 8)
const TUint KHoSysCfgLcdcAhbClk	= 0x12C;		// CSL_LCDC_ENA_AHB_CLK
const TInt KLcdcSpinMax		= 200000;

static TBool LcdcWaitNotFull(TUint32 aBase)
	{
	for (TInt i = 0; i < KLcdcSpinMax; i++)
		if (!(Reg32(aBase + KHoLcdcStatus) & KLcdcStatusFifoFull))
			return ETrue;
	return EFalse;
	}

static TBool LcdcCmd(TUint32 aBase, TUint32 aCmd)
	{
	if (!LcdcWaitNotFull(aBase))
		return EFalse;
	SetReg32(aBase + KHoLcdcCmdr, aCmd);
	return ETrue;
	}

static TBool LcdcData(TUint32 aBase, TUint32 aData)
	{
	if (!LcdcWaitNotFull(aBase))
		return EFalse;
	SetReg32(aBase + KHoLcdcDatr, aData);
	return ETrue;
	}

#ifdef SYBORG_FB_N95
// push statistics, printed every 10 s: checks, frames sent, time in cache discard, read and compare,
// and sending (CPU time to start a DMA frame, or the whole CPU push), and the DMA frame time
static TUint32 StChecks, StSends, StBusy, StSyncUs, StReadUs, StSendUs, StDmaUs, StDmaFrames, StLastUs;
static TUint32 StDmaExactUs, StDmaExactN;
static TUint32 StSync;							// synchronous pushes (WSERV's updates)
static TUint32 SyncIn, SyncOut;					// running totals: entered / left (in > out: stuck inside)
static TBool ReadCached = ETrue;		// board config lcd.cached=0: read the uncached mapping
// screen column -> panel column and screen row -> panel row, -1 where not drawn. A 240x320 screen
// (the 5800 user side with tools/totoro/qvgafill.py, the default since 2026-11-21) is the panel 1:1.
// A 360x640 one: rows at 1/2 scale; columns at 1/2 scale centred between black bars, or with
// lcd.stretch (default) at 2/3 scale over the whole width (2 of every 3 columns, everything 1/3 wider).
static TInt16 MapX[1024], MapY[1024];
static TBool Filter;					// board config lcd.filter (default 0): ComposeFiltered for 360x640

static void BuildMaps(TInt aScreenW, TInt aScreenH, TBool aStretch)
	{
	const TInt w = KTotoroLcdWidth, h = KTotoroLcdHeight;
	for (TInt sx = 0; sx < aScreenW && sx < 1024; sx++)
		{
		TInt x;
		if (aStretch || aScreenW == w)
			x = (sx * w) % aScreenW < w ? (sx * w) / aScreenW : -1;	// one screen column per panel column
		else
			x = (sx & 1) ? -1 : sx / 2 + (w - aScreenW / 2) / 2;
		MapX[sx] = (TInt16)(x >= 0 && x < w ? x : -1);
		}
	for (TInt sy = 0; sy < aScreenH && sy < 1024; sy++)
		{
		const TInt y = (sy * h) % aScreenH < h ? (sy * h) / aScreenH : -1;	// one screen row per panel row
		MapY[sy] = (TInt16)(y >= 0 && y < h ? y : -1);
		}
	}

static void PushStats(TBool aDma)
	{
	const TUint32 now = TotoroPerfUs();
	if (now - StLastUs < 30000000)		// every 30 s (8 KB log ring)
		return;
	const TUint32 updates = FbReg(KFbRegUpdates);
	SetFbReg(KFbRegUpdates, 0);
	Kern::Printf("totoro LCD: %d synchronous pushes (total in %d out %d)", StSync, SyncIn, SyncOut);
	StSync = 0;
	Kern::Printf("totoro LCD: %d WSERV updates, %d checks, %d sent, %d skipped busy in %d ms; per check: discard %d us, "
				 "read %d us; per frame: start %d us, %s %d us, DMA exact %d us (%d timed)",
				 updates, StChecks, StSends, StBusy, (now - StLastUs) / 1000, StChecks ? StSyncUs / StChecks : 0,
				 StChecks ? StReadUs / StChecks : 0, StSends ? StSendUs / StSends : 0,
				 aDma ? "DMA done within" : "CPU", StDmaFrames ? StDmaUs / StDmaFrames : 0,
				 StDmaExactN ? StDmaExactUs / StDmaExactN : 0, StDmaExactN);
	StChecks = StSends = StBusy = StSyncUs = StReadUs = StSendUs = StDmaUs = StDmaFrames = 0;
	StDmaExactUs = StDmaExactN = 0;
	StLastUs = now;
	}

// DMA controller (ARM PL080 layout, arch/arm/plat-bcmap/include/plat/dma.h)
const TPhysAddr KDmacPhys = 0x08020000;
const TPhysAddr KLcdcDatrPhys = 0x08030004;
const TUint KHoDmacTcClear = 0x008, KHoDmacErrClear = 0x010, KHoDmacRawErr = 0x018, KHoDmacConfig = 0x030;
const TUint KHoDmaCh0 = 0x100;			// channel 0: src, dst, lli, control, config
const TUint KHoSysCfgDmacAhbClk = 0x134;	// SYSCFG DMAC_AHB_CLK_EN
const TUint32 KDmaCtlTcInt = 0x80000000, KDmaCtlSrcIncr = 0x04000000, KDmaCtlDstWidth32 = 0x00400000,
	KDmaCtlSrcWidth32 = 0x00080000, KDmaCtlDstBurst16 = 0x00018000, KDmaCtlSrcBurst32 = 0x00004000;
const TUint32 KDmaCfgMemToPeri = 0x00000800, KDmaCfgEnable = 1;
const TInt KDmaPeriLcd = 19;			// REG_DMA_PERIPHERAL_LCD
const TInt KDmaChunkWords = 4080;		// per list item (12-bit transfer size)
const TUint32 KLcdcCrDma = 1u << 31;	// REG_LCDC_CR_ENABLE_DMA
const TUint32 KDmaTimeoutUs = 200000;

// The turned screen at 1/2 scale into the panel-sized shadow (30-pixel bars stay 0). Screen (sx, sy) of
// ScreenW x ScreenH shows picture (px, py) as syborg_fb.c turns it; panel (x, y) = (sx / 2 + bar, sy / 2)
// for even sx, sy. The frame buffer is read in memory order through a cached view (its lines dropped
// first: Wserv draws through the uncached mapping), 8 used picture rows at a time, so that both the
// reads and the shadow writes stay in the cache. True if the shadow changed.
// lcd.filter: the 360x640 screen in 3x2 blocks, each to 2 panel pixels (lcd_filter.h). The dirty box grows to
// whole blocks. A screen step is a constant frame buffer step in every rotation (dx: next screen column,
// dy: next screen row), so a block is one base address and two strides. Blocks go along the picture's
// memory rows (outer loop over the block coordinate that moves across rows), so reads stay in the cache.
TBool DLcdPowerHandler::ComposeFiltered(TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	const TUint32* p = (const TUint32*)(ReadCached ? iActiveRead : iActiveLin);
	const TInt w = KTotoroLcdWidth;
	const TUint32 t0 = TotoroPerfUs();
	TUint32 syncUs = 0;
	const TInt pitch = iVideoInfo.iOffsetBetweenLines >> 2;
	const TUint rot = FbReg(KFbRegOrientation) & 3;
	const TInt pw = (rot & 1) ? ScreenH : ScreenW, ph = (rot & 1) ? ScreenW : ScreenH;
	// blocks: columns [bx0, bx1) of 3 screen columns, rows [by0, by1) of 2 screen rows
	const TInt bx0 = aX0 / 3, bx1 = Min((aX1 + 2) / 3, ScreenW / 3);
	const TInt by0 = aY0 / 2, by1 = Min((aY1 + 1) / 2, ScreenH / 2);
	if (bx0 >= bx1 || by0 >= by1)
		return EFalse;
	// screen (sx, sy) -> picture (qx, qy) as syborg_fb.c turns it; dx, dy in words
	TInt dx, dy;
	switch (rot)
		{
	case 0:  dx = 1;      dy = pitch;  break;
	case 1:  dx = -pitch; dy = 1;      break;
	case 2:  dx = -1;     dy = -pitch; break;
	default: dx = pitch;  dy = -1;     break;
		}
	#define PIC(sx, sy) (rot == 0 ? p + (sy) * pitch + (sx) : \
						 rot == 1 ? p + (ph - 1 - (sx)) * pitch + (sy) : \
						 rot == 2 ? p + (ph - 1 - (sy)) * pitch + (pw - 1 - (sx)) : \
									p + (sx) * pitch + (pw - 1 - (sy)))
	if (ReadCached)
		{
		// drop the cached lines of the picture box first (Wserv draws through the uncached mapping)
		const TInt sx0 = 3 * bx0, sx1 = 3 * bx1 - 1, sy0 = 2 * by0, sy1 = 2 * by1 - 1;
		const TUint32* c0 = PIC(sx0, sy0);
		const TUint32* c1 = PIC(sx1, sy1);
		const TUint32* lo = Min(c0, c1);
		const TUint32* hi = Max(c0, c1);
		const TInt qx0 = (lo - p) % pitch, qx1 = (hi - p) % pitch;
		const TInt x0 = Min(qx0, qx1), x1 = Max(qx0, qx1);
		const TUint32 ts = TotoroPerfUs();
		for (const TUint32* row = p + ((lo - p) / pitch) * pitch; row <= p + ((hi - p) / pitch) * pitch; row += pitch)
			Cache::SyncMemoryBeforeDmaRead((TLinAddr)(row + x0), (x1 - x0 + 1) * 4);	// invalidates
		syncUs = TotoroPerfUs() - ts;
		}
	TBool changed = EFalse;
	unsigned int out[2];
	// portrait UI (rotations 1/3): a picture row is a screen column; landscape (0/2): a screen row
	const TBool colsOuter = rot & 1;
	const TInt nOuter = colsOuter ? bx1 - bx0 : by1 - by0, nInner = colsOuter ? by1 - by0 : bx1 - bx0;
	for (TInt i = 0; i < nOuter; i++)
		for (TInt j = 0; j < nInner; j++)
			{
			const TInt bx = colsOuter ? bx0 + i : bx0 + j, by = colsOuter ? by0 + j : by0 + i;
			LcdFilterBlock((const unsigned int*)PIC(3 * bx, 2 * by), dx, dy, out);
			TUint32* d = iShadow + by * w + 2 * bx;
			if (d[0] != out[0] || d[1] != out[1])
				{
				d[0] = out[0];
				d[1] = out[1];
				changed = ETrue;
				}
			}
	#undef PIC
	++StChecks;
	StSyncUs += syncUs;
	StReadUs += TotoroPerfUs() - t0 - syncUs;
	return changed;
	}

TBool DLcdPowerHandler::ComposeFrame(TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	if (Filter)
		return ComposeFiltered(aX0, aY0, aX1, aY1);
	const TUint32* p = (const TUint32*)(ReadCached ? iActiveRead : iActiveLin);
	const TInt w = KTotoroLcdWidth, h = KTotoroLcdHeight;
	const TUint32 t0 = TotoroPerfUs();
	TUint32 syncUs = 0;
	const TInt pitch = iVideoInfo.iOffsetBetweenLines >> 2;
	const TUint rot = FbReg(KFbRegOrientation) & 3;
	const TInt pw = (rot & 1) ? ScreenH : ScreenW, ph = (rot & 1) ? ScreenW : ScreenH;
	// the screen box [aX0, aX1) x [aY0, aY1) as a picture box [px0, px1] x [py0, py1]
	TInt px0, py0, px1, py1;
	{
	const TInt cx[2] = { aX0, aX1 - 1 }, cy[2] = { aY0, aY1 - 1 };
	px0 = py0 = KMaxTInt;
	px1 = py1 = -1;
	for (TInt i = 0; i < 2; i++)
		{
		TInt qx, qy;
		switch (rot)
			{
		case 0:  qx = cx[i];           qy = cy[i];           break;
		case 1:  qx = cy[i];           qy = ph - 1 - cx[i];  break;
		case 2:  qx = pw - 1 - cx[i];  qy = ph - 1 - cy[i];  break;
		default: qx = pw - 1 - cy[i];  qy = cx[i];           break;
			}
		px0 = Min(px0, qx); px1 = Max(px1, qx);
		py0 = Min(py0, qy); py1 = Max(py1, qy);
		}
	px0 = Max(px0, 0); py0 = Max(py0, 0);
	px1 = Min(px1, pw - 1); py1 = Min(py1, ph - 1);
	}
	enum { KBand = 8 };
	const TUint32* rows[KBand];
	TInt fixedPanel[KBand];		// the panel x (rotations 1/3) or y (0/2) this picture row gives
	TInt n = 0;
	TBool changed = EFalse;
	for (TInt py = py0; py <= py1 + 1; py++)
		{
		if (py <= py1)
			{
			// the screen coordinate this picture row fixes: sy for rotations 0/2, sx for 1/3
			const TInt fixed = (rot == 0 || rot == 3) ? py : ph - 1 - py;
			const TInt fp = (rot & 1) ? MapX[fixed] : MapY[fixed];
			if (fp >= 0)
				{
				rows[n] = p + py * pitch;
				fixedPanel[n] = fp;
				if (ReadCached)
					{
					const TUint32 ts = TotoroPerfUs();
					Cache::SyncMemoryBeforeDmaRead((TLinAddr)(rows[n] + px0), (px1 - px0 + 1) * 4);	// invalidates
					syncUs += TotoroPerfUs() - ts;
					}
				++n;
				}
			}
		if (n < KBand && !(py == py1 + 1 && n > 0))
			continue;
		for (TInt px = px0; px <= px1; px++)
			{
			const TInt other = (rot < 2) ? px : pw - 1 - px;	// sx for 0/2, sy for 1/3
			const TInt op = (rot & 1) ? MapY[other] : MapX[other];
			if (op < 0)
				continue;
			for (TInt r = 0; r < n; r++)
				{
				const TInt x = (rot & 1) ? fixedPanel[r] : op, y = (rot & 1) ? op : fixedPanel[r];
				TUint32& d = iShadow[y * w + x];
				const TUint32 v = rows[r][px];
				if (d != v)
					{
					d = v;
					changed = ETrue;
					}
				}
			}
		n = 0;
		}
	++StChecks;
	StSyncUs += syncUs;
	StReadUs += TotoroPerfUs() - t0 - syncUs;
	return changed;
	}

// After a DMA frame: the LCDC back to CPU writes (FIFO drained first)
void DLcdPowerHandler::DmaFinish()
	{
	const TUint32 base = iPortAddr;
	for (TInt i = 0; i < KLcdcSpinMax; i++)
		if (Reg32(base + KHoLcdcStatus) & KLcdcStatusFifoEmpty)
			break;
	SetReg32(base + KHoLcdcCr, Reg32(base + KHoLcdcCr) & ~(KLcdcCrDma | KLcdcCrUnpacked888));
	iDmaBusy = EFalse;
	}

// True while the last DMA frame is still going; stops a stuck one and falls back to CPU writes
TBool DLcdPowerHandler::DmaPending()
	{
	if (!iDmaBusy)
		return EFalse;
	const TUint32 ch = iDmac + KHoDmaCh0;
	const TUint32 el = TotoroPerfUs() - iDmaStartUs;
	if (Reg32(ch + 0x10) & KDmaCfgEnable)
		{
		if (el < KDmaTimeoutUs)
			return ETrue;
		Kern::Printf("totoro LCD: DMA frame stuck after %d us (src %08x control %08x config %08x, raw err %08x), using CPU writes",
					 el, Reg32(ch), Reg32(ch + 0x0C), Reg32(ch + 0x10), Reg32(iDmac + KHoDmacRawErr));
		SetReg32(ch + 0x10, Reg32(ch + 0x10) & ~KDmaCfgEnable);
		iUseDma = EFalse;
		iForceSend = ETrue;
		}
	else
		{
		StDmaUs += el;
		++StDmaFrames;
		}
	DmaFinish();
	return EFalse;
	}

void DLcdPowerHandler::DmaStart()
	{
	const TUint32 ch = iDmac + KHoDmaCh0;
	Cache::SyncMemoryBeforeDmaWrite((TLinAddr)iShadow, KTotoroLcdWidth * KTotoroLcdHeight * 4);	// cleans
	SetReg32(KHwBaseSysCfg + KHoSysCfgDmacAhbClk, 1);
	SetReg32(iDmac + KHoDmacConfig, 1);
	SetReg32(iDmac + KHoDmacTcClear, 1);
	SetReg32(iDmac + KHoDmacErrClear, 1);
	SetReg32(iPortAddr + KHoLcdcCr, Reg32(iPortAddr + KHoLcdcCr) | KLcdcCrUnpacked888 | KLcdcCrDma);
	SetReg32(ch + 0x00, iLli[0]);
	SetReg32(ch + 0x04, iLli[1]);
	SetReg32(ch + 0x08, iLli[2]);
	SetReg32(ch + 0x0C, iLli[3]);
	iDmaStartUs = TotoroPerfUs();
	iDmaBusy = ETrue;
	SetReg32(ch + 0x10, (KDmaPeriLcd << 6) | KDmaCfgMemToPeri | KDmaCfgEnable);
	// every 32nd frame: wait for it here, to know the real transfer time (the checks only bound it)
	static TUint DmaFrameNo;
	if ((++DmaFrameNo & 31) == 0)
		{
		while ((Reg32(ch + 0x10) & KDmaCfgEnable) && TotoroPerfUs() - iDmaStartUs < KDmaTimeoutUs)
			{}
		if (!(Reg32(ch + 0x10) & KDmaCfgEnable))
			{
			StDmaExactUs += TotoroPerfUs() - iDmaStartUs;
			++StDmaExactN;
			}
		}
	}

// list items for one whole frame from the shadow into the LCDC data register (built once)
void DLcdPowerHandler::DmaBuildList()
	{
	const TInt words = KTotoroLcdWidth * KTotoroLcdHeight;
	iLliCount = (words + KDmaChunkWords - 1) / KDmaChunkWords;
	for (TInt i = 0; i < iLliCount; i++)
		{
		const TInt n = Min(KDmaChunkWords, words - i * KDmaChunkWords);
		TUint32* l = iLli + 4 * i;
		l[0] = iShadowPhys + i * KDmaChunkWords * 4;
		l[1] = KLcdcDatrPhys;
		l[2] = (i + 1 < iLliCount) ? iLliPhys + 16 * (i + 1) : 0;
		l[3] = (TUint32)n | KDmaCtlSrcBurst32 | KDmaCtlDstBurst16 | KDmaCtlSrcWidth32 | KDmaCtlDstWidth32 |
			KDmaCtlSrcIncr | ((i + 1 == iLliCount) ? KDmaCtlTcInt : 0);
		}
	Cache::SyncMemoryBeforeDmaWrite((TLinAddr)iLli, 16 * iLliCount);
	}
#endif

#ifdef SYBORG_FB_N95
// WSERV's updates arrive synchronously (TotoroFbUpdate from qembian's d_display, ctl 8/9): WSERV has just
// drawn the area and waits in the call, so the area is read complete, never half drawn (the timer-driven
// reads used to catch areas cleared to black before painting: black flashes, owner 2026-11-17)
static DLcdPowerHandler* TheLcd;
static void SyncUpdateFn(TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	DLcdPowerHandler* h = TheLcd;
	if (!h || !h->iRefreshOn)
		return;
	++StSync;
	++SyncIn;
	h->PushLocked(ETrue, aX0, aY0, aX1, aY1);
	++SyncOut;
	}
#endif

TBool DLcdPowerHandler::PushFrame()
	{
	return PushLocked(EFalse, 0, 0, 0, 0);
	}

TBool DLcdPowerHandler::PushLocked(TBool aSync, TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	if (iPushLock)
		{
		NKern::ThreadEnterCS();
		Kern::MutexWait(*iPushLock);
		}
	const TBool r = PushFrameBody(aSync, aX0, aY0, aX1, aY1);
	if (iPushLock)
		{
		Kern::MutexSignal(*iPushLock);
		NKern::ThreadLeaveCS();
		}
	return r;
	}

// True if a frame went to the panel (or started on its way, by DMA). aSync: WSERV's update of the box
// [aX0, aX1) x [aY0, aY1), else the refresh timer's check.
TBool DLcdPowerHandler::PushFrameBody(TBool aSync, TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	const TUint32 base = iPortAddr;
	const TUint32* p = (const TUint32*)iActiveLin;
	const TInt w = KTotoroLcdWidth;
	const TInt h = KTotoroLcdHeight;
	if (!p)
		return EFalse;
	const TUint32 t0 = TotoroPerfUs();
	TUint32 c = KHwBaseScratch + KHoCrumb + 4 * KCrumbLcdUs;
	const TUint32* src = p;
	TInt pitch = iVideoInfo.iOffsetBetweenLines >> 2;
#ifdef SYBORG_FB_N95
	if (!iShadow || !iActiveRead)
		return EFalse;
	if (aSync)
		{
		// the panel must not get a mix of two frames: wait for the transfer in flight (~7.5 ms at most;
		// DmaPending gives up after 200 ms)
		while (DmaPending())
			{}
		}
	else if (DmaPending())
		{
		++StBusy;
		PushStats(iUseDma);
		return ETrue;		// the picture is changing: keep the fast rate
		}
	TInt dx0 = 0, dy0 = 0, dx1 = ScreenW, dy1 = ScreenH;
	if (aSync)
		{
		dx0 = Max(aX0, 0); dy0 = Max(aY0, 0); dx1 = aX1; dy1 = aY1;
		iLastSyncUs = t0;
		// every 500 ms one of WSERV's updates covers the whole screen (WSERV waits, so nothing it draws
		// is half done): areas drawn but never reported (the Bounce game's bottom third stayed white
		// while its playfield kept being reported) reach the panel too
		// (Bounce's "unreported" part was its landscape rects read as portrait, fixed in d_display; this is
		// only a safety net now)
		if (t0 - iLastFullScanUs >= 500000)
			{
			dx0 = dy0 = 0; dx1 = ScreenW; dy1 = ScreenH;
			iLastFullScanUs = t0;
			}
		}
	else
		{
		// without the synchronous path (an older d_display): WSERV's dirty box from the fb registers
		const TInt irq = NKern::DisableAllInterrupts();
		const TBool dirty = FbReg(KFbRegDirty) != 0;
		if (dirty)
			{
			dx0 = FbReg(KFbRegDirtyX0); dy0 = FbReg(KFbRegDirtyY0);
			dx1 = FbReg(KFbRegDirtyX1); dy1 = FbReg(KFbRegDirtyY1);
			SetFbReg(KFbRegDirty, 0);
			}
		NKern::RestoreInterrupts(irq);
		// drawing WSERV never reports: compare the whole screen every 500 ms, but only when nothing was
		// reported for 500 ms (nobody is drawing, so nothing is caught half drawn)
		const TBool fullScan = iForceSend ||
			(t0 - iLastSyncUs >= 500000 && t0 - iLastFullScanUs >= 500000);
		if (fullScan)
			{
			dx0 = dy0 = 0; dx1 = ScreenW; dy1 = ScreenH;
			iLastFullScanUs = t0;
			}
		else if (!dirty)
			{
			PushStats(iUseDma);
			return EFalse;
			}
		}
	dx1 = Min(dx1, ScreenW); dy1 = Min(dy1, ScreenH);
	if ((dx0 >= dx1 || dy0 >= dy1 || !ComposeFrame(dx0, dy0, dx1, dy1)) && !iForceSend)
		{
		SetReg32(c, Reg32(c) + (TotoroPerfUs() - t0));
		PushStats(iUseDma);
		return EFalse;
		}
	iForceSend = EFalse;
	const TUint32 tSend = TotoroPerfUs();
	src = iShadow;
	pitch = w;
#endif

	SetReg32(KHwBaseSysCfg + KHoSysCfgLcdcAhbClk, 1);
	TBool ok = LcdcCmd(base, 0x2A) &&
		LcdcData(base, 0) && LcdcData(base, 0) &&
		LcdcData(base, (w - 1) >> 8) && LcdcData(base, (w - 1) & 0xFF) &&
		LcdcCmd(base, 0x2B) &&
		LcdcData(base, 0) && LcdcData(base, 0) &&
		LcdcData(base, (h - 1) >> 8) && LcdcData(base, (h - 1) & 0xFF) &&
		LcdcCmd(base, 0x2C);
	if (!ok)
		return EFalse;
#ifdef SYBORG_FB_N95
	if (iUseDma)
		{
		DmaStart();
		++iFrames;
		VarCrumb(EVarCrumbFrames, iFrames);
		SetReg32(c, Reg32(c) + (TotoroPerfUs() - t0));
		++StSends;
		StSendUs += TotoroPerfUs() - tSend;
		PushStats(ETrue);
		return ETrue;
		}
#endif
	SetReg32(base + KHoLcdcCr, Reg32(base + KHoLcdcCr) | KLcdcCrUnpacked888);
	for (TInt y = 0; y < h && ok; y++)
		{
		const TUint32* line = src + y * pitch;
		if (iFifoPerWord)
			{
			for (TInt x = 0; x < w; x++)
				if (!LcdcData(base, line[x]))
					{
					ok = EFalse;
					break;
					}
			continue;
			}
		// 8 words per check of the FIFO's half-full flag instead of a FULL poll per word
		for (TInt x = 0; x < w; x += KLcdcBurst)
			{
			TInt i = 0;
			while (i < KLcdcSpinMax && (Reg32(base + KHoLcdcStatus) & KLcdcStatusFifoHalf))
				++i;
			if (i == KLcdcSpinMax)
				{
				Kern::Printf("totoro LCD: FIFO half flag stuck (status %08x), polling per word", Reg32(base + KHoLcdcStatus));
				iFifoPerWord = ETrue;
				ok = EFalse;
				iForceSend = ETrue;
				break;
				}
			volatile TUint32* datr = (volatile TUint32*)(base + KHoLcdcDatr);
			const TUint32* q = line + x;
			datr[0] = q[0]; datr[0] = q[1]; datr[0] = q[2]; datr[0] = q[3];
			datr[0] = q[4]; datr[0] = q[5]; datr[0] = q[6]; datr[0] = q[7];
			}
		}
	for (TInt i = 0; i < KLcdcSpinMax; i++)
		if (Reg32(base + KHoLcdcStatus) & KLcdcStatusFifoEmpty)
			break;
	SetReg32(base + KHoLcdcCr, Reg32(base + KHoLcdcCr) & ~KLcdcCrUnpacked888);
	++iFrames;
	VarCrumb(EVarCrumbFrames, iFrames);
	SetReg32(c, Reg32(c) + (TotoroPerfUs() - t0));
#ifdef SYBORG_FB_N95
	++StSends;
	StSendUs += TotoroPerfUs() - tSend;
	PushStats(EFalse);
#endif
	return ok;
	}

void DLcdPowerHandler::RefreshDfcFn(TAny* aPtr)
	{
	DLcdPowerHandler& h = *(DLcdPowerHandler*)aPtr;
	if (!h.iRefreshOn)
		return;
	if (h.PushFrame())
		h.iQuietChecks = 0;
	else if (h.iQuietChecks < KMaxTInt)
		++h.iQuietChecks;
	// fast while the picture changes, slow after about a second without changes
	const TInt fast = h.iFastTicks > 0 ? h.iFastTicks : KTotoroRefreshTicks;
	h.iRefreshTimer.OneShot(h.iQuietChecks * fast > 1024 ? KTotoroRefreshIdleTicks : fast, h.iRefreshDfc);
	}

void DLcdPowerHandler::PowerUpLcd(TBool aSecure)
{
  iActiveLin = aSecure ? iSecureChunk->LinearAddress() : iChunk->LinearAddress();
  DPlatChunkHw* rd = aSecure ? iSecureReadChunk : iReadChunk;
  iActiveRead = rd ? rd->LinearAddress() : 0;
  Kern::Printf("totoro LCD: power up, fb lin %08x phys %08x", iActiveLin, aSecure ? iSecurevRamPhys : ivRamPhys);
#ifdef SYBORG_FB_N95
  if (SleepEnabled)
    {
    if (iPushLock)
      {
      NKern::ThreadEnterCS();
      Kern::MutexWait(*iPushLock);
      }
    SetReg32(KHwBaseSysCfg + KHoSysCfgLcdcAhbClk, 1);
    LcdcCmd(iPortAddr, 0x29);	// DCS Display ON
    if (iPushLock)
      {
      Kern::MutexSignal(*iPushLock);
      NKern::ThreadLeaveCS();
      }
    TotoroBacklightDisplay(ETrue);
    }
#endif
  iForceSend = ETrue;
  if (!iRefreshOn)
    {
    iRefreshOn = ETrue;
    iRefreshTimer.OneShot(1, iRefreshDfc);
    }
}

void DLcdPowerHandler::PowerDownLcd()
{
  iRefreshOn = EFalse;
  iRefreshTimer.Cancel();
  iRefreshDfc.Cancel();
#ifdef SYBORG_FB_N95
  if (SleepEnabled)
    {
    TotoroBacklightDisplay(EFalse);
    if (iPushLock)
      {
      NKern::ThreadEnterCS();
      Kern::MutexWait(*iPushLock);
      }
    while (DmaPending())
      {}
    SetReg32(KHwBaseSysCfg + KHoSysCfgLcdcAhbClk, 1);
    LcdcCmd(iPortAddr, 0x28);	// DCS Display OFF
    if (iPushLock)
      {
      Kern::MutexSignal(*iPushLock);
      NKern::ThreadLeaveCS();
      }
    }
#endif
}

DLcdPowerHandler::DLcdPowerHandler()
	:	DPowerHandler(KLitLcd),
		iMsgQ(rxMsg,this,NULL,1),
		iPowerUpDfc(&power_up_dfc,this,6),
		iPowerDownDfc(&power_down_dfc,this,7),
		iRefreshDfc(&DLcdPowerHandler::RefreshDfcFn,this,1)
{
}

void DLcdPowerHandler::ScreenInfo(TScreenInfoV01& anInfo)
{
  anInfo.iWindowHandleValid = EFalse;
  anInfo.iWindowHandle = NULL;
  anInfo.iScreenAddressValid = ETrue;
  anInfo.iScreenAddress = (TAny *)(iChunk->LinearAddress());
  anInfo.iScreenSize.iWidth = iVideoInfo.iSizeInPixels.iWidth;
  anInfo.iScreenSize.iHeight = iVideoInfo.iSizeInPixels.iHeight;
}

void DLcdPowerHandler::HandleMsg(TMessageBase* aMsg)
{
  if(aMsg->iValue)
	DisplayOn();
  else
	DisplayOff();
  aMsg->Complete(KErrNone,ETrue);
}

void DLcdPowerHandler::WsSwitchOnScreen()
{
  TThreadMessage& m = Kern::Message();
  m.iValue = ETrue;
  m.SendReceive(&iMsgQ);
}

void DLcdPowerHandler::WsSwitchOffScreen()
{
  TThreadMessage& m = Kern::Message();
  m.iValue = EFalse;
  m.SendReceive(&iMsgQ);
}

TInt DLcdPowerHandler::GetCurrentDisplayModeInfo(TVideoInfoV01& aInfo, TBool aSecure)
{
  NKern::FMWait(&iLock);
  if(aSecure)
	aInfo = iSecureVideoInfo;
  else
	aInfo = iVideoInfo;
  NKern::FMSignal(&iLock);
  return KErrNone;
}

TInt DLcdPowerHandler::GetSpecifiedDisplayModeInfo(TInt aMode, TVideoInfoV01& aInfo)
{
  // qembian: the flipped flag (TSurfaceId::TScreenSurfaceUsage::EHalFlippedFlag) asks for the mode
  // turned by 90 degrees. The screen driver reports 90/270 orientations only if this answers
  // (CScreenDeviceHelper::DeviceOrientationsAvailable), and WSERV refuses direct screen access in a turned
  // scene otherwise ("Current Rotation Mode not supported by the DSA device": games' intro videos)
  const TInt KFlipped = (TInt)0x80000000;
  TBool flipped = (aMode & KFlipped) != 0;
  aMode &= ~KFlipped;
  if(aMode < 0 || aMode >= KConfigLcdNumberOfDisplayModes)
	return KErrArgument;
  
  NKern::FMWait(&iLock);
  aInfo = iVideoInfo;
  NKern::FMSignal(&iLock);

  if(aMode != aInfo.iDisplayMode)
	{

	  aInfo.iOffsetToFirstPixel = KConfigOffsetToFirstPixel;

	  aInfo.iIsPalettized       = KConfigIsPalettized;

	  aInfo.iOffsetBetweenLines = iVideoInfo.iOffsetBetweenLines; //Offset depends on width of framebuffer

	  aInfo.iBitsPerPixel       = KConfigBitsPerPixel;
	}
  if(flipped)
	{
	  TInt w = aInfo.iSizeInPixels.iWidth;
	  aInfo.iSizeInPixels.iWidth = aInfo.iSizeInPixels.iHeight;
	  aInfo.iSizeInPixels.iHeight = w;
	  w = aInfo.iSizeInTwips.iWidth;
	  aInfo.iSizeInTwips.iWidth = aInfo.iSizeInTwips.iHeight;
	  aInfo.iSizeInTwips.iHeight = w;
	  aInfo.iOffsetBetweenLines = aInfo.iSizeInPixels.iWidth * 4;	// 32 bpp frame buffer, a turned line
	}
  return KErrNone;
}

TInt DLcdPowerHandler::AllocateFrameBuffer()
{
// Allocate physical RAM for video
	
	//read width and height of display from board model and allocate size
	TInt width = KTotoroLcdWidth;		// totoro: fixed panel, no board registers
	TInt height = KTotoroLcdHeight;
	TInt twipsW = KConfigLcdWidthInTwips, twipsH = KConfigLcdHeightInTwips;
#ifdef SYBORG_FB_N95
	ScreenW = BoardConfigIntValue("lcd.width", 360);
	ScreenH = BoardConfigIntValue("lcd.height", 640);
	const TBool native = ScreenW == KTotoroLcdWidth && ScreenH == KTotoroLcdHeight;	// 240x320: 1:1
	if (!native && (ScreenW < 2 * KTotoroLcdWidth / 3 || ScreenW > 2 * KTotoroLcdWidth || ScreenH != 2 * KTotoroLcdHeight))
		{
		Kern::Printf("totoro LCD: screen %dx%d neither the panel's nor drawable at 1/2 scale, using 360x640", ScreenW, ScreenH);
		ScreenW = 360; ScreenH = 640;
		}
	width = ScreenW;
	height = ScreenH;
	if (!native)
		twipsW = KConfigLcdWidthInTwips * (ScreenW / 2) / KTotoroLcdWidth;	// the 180 drawn columns
#endif
	
	TInt vSize = 4*width*height; //*4 as 32bits per pixel
#ifdef SYBORG_FB_N95
	// N95 (docs/hacks.md H-lcd-native-landscape): the display driver's scan line is 320 pixels at
	// every rotation (portrait 240x320 uses 240 of them, the landscape picture of the native
	// rotation all 320), so the buffer is 320 lines of 320 pixels.
	TInt n95Line = width > height ? width : height;
	vSize = 4*n95Line*n95Line;
#endif

	NKern::ThreadEnterCS();
	TInt r = Epoc::AllocPhysicalRam(vSize,Syborg::VideoRamPhys);
	if (r != KErrNone)
	{
	        NKern::ThreadLeaveCS();
		Kern::Fault("AllocVideoRam",r);
	}

	// Map the video RAM
	ivRamPhys = TSyborg::VideoRamPhys();

	r = DPlatChunkHw::New(iChunk,ivRamPhys,vSize,EMapAttrUserRw|EMapAttrBufferedC);

	NKern::ThreadLeaveCS();

	if(r != KErrNone)
	  return r;

	TUint* pV = (TUint*)iChunk->LinearAddress();
#ifdef SYBORG_FB_N95
	{
	// the shadow (and the DMA list items after it): physically contiguous, cached
	const TInt shadowBytes = KTotoroLcdWidth * KTotoroLcdHeight * 4;
	const TInt allocBytes = shadowBytes + 0x1000;
	NKern::ThreadEnterCS();
	TInt rs = Epoc::AllocPhysicalRam(allocBytes, iShadowPhys);
	if (rs == KErrNone)
		rs = DPlatChunkHw::New(iShadowChunk, iShadowPhys, allocBytes, EMapAttrSupRw | EMapAttrCachedMax);
	if (rs == KErrNone)
		rs = DPlatChunkHw::New(iDmacChunk, KDmacPhys, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
	NKern::ThreadLeaveCS();
	if (rs == KErrNone)
		{
		iShadow = (TUint32*)iShadowChunk->LinearAddress();
		memclr(iShadow, shadowBytes);
		iLli = iShadow + shadowBytes / 4;
		iLliPhys = iShadowPhys + shadowBytes;
		iDmac = iDmacChunk->LinearAddress();
		DmaBuildList();
		iUseDma = BoardConfigIntValue("lcd.dma", 1) != 0;
		NKern::ThreadEnterCS();
		TInt rm = Kern::MutexCreate(iPushLock, _L("LcdPush"), KMutexOrdGeneral0);
		NKern::ThreadLeaveCS();
		if (rm == KErrNone && BoardConfigIntValue("lcd.sync", 1))
			{
			TheLcd = this;
			TotoroFbRegister(SyncUpdateFn);
			}
		Kern::Printf("totoro LCD: synchronous WSERV updates %s", TheLcd ? "on" : "off");
		}
	Kern::Printf("totoro LCD: shadow %d at %08x (phys %08x), DMA %s, %d list items", rs, iShadow, iShadowPhys,
				 iUseDma ? "on" : "off", iLliCount);
	}
	ReadCached = BoardConfigIntValue("lcd.cached", 1) != 0;
	SleepEnabled = BoardConfigIntValue("lcd.sleep", 1) != 0;
	BuildMaps(ScreenW, ScreenH, BoardConfigIntValue("lcd.stretch", 1) != 0);
	Filter = BoardConfigIntValue("lcd.filter", 0) != 0 && BoardConfigIntValue("lcd.stretch", 1) != 0 &&
			 2 * ScreenW == 3 * KTotoroLcdWidth && ScreenH == 2 * KTotoroLcdHeight;
	Kern::Printf("totoro LCD: %s downscale", Filter ? "filtered (lcd.filter=1)" : "nearest-pixel (lcd.filter=0)");
	TInt fps = BoardConfigIntValue("lcd.fps", KTotoroDefaultFps);
	if (fps < 1 || fps > 60)
		fps = KTotoroDefaultFps;
	iFastTicks = NKern::TimerTicks(1000 / fps);
	Kern::Printf("totoro LCD: shadow %08x, up to %d checks/s (%d ticks)", iShadow, fps, iFastTicks);
#endif

	// Allocate physical RAM for secure display
	NKern::ThreadEnterCS();
	r = Epoc::AllocPhysicalRam(vSize,Syborg::VideoRamPhysSecure);
	if (r != KErrNone)
	{
	        NKern::ThreadLeaveCS();
		Kern::Fault("AllocVideoRam 2",r);
	}
	// the address this allocation returned: the two buffers are adjacent only when RAM happens to be free
	// right after the first (N8 025.007: the page after it held a page table, AssignPage faulted)
	iSecurevRamPhys = TSyborg::VideoRamPhysSecure();
	TInt r2 = DPlatChunkHw::New(iSecureChunk,iSecurevRamPhys,vSize,EMapAttrUserRw|EMapAttrBufferedC);

	NKern::ThreadLeaveCS();

	if(r2 != KErrNone)
	  return r2;

	TUint* pV2 = (TUint*)iSecureChunk->LinearAddress();
#ifdef SYBORG_FB_N95
	// cached supervisor-only views for the panel push's reads; Symbian's own mappings stay uncached
	NKern::ThreadEnterCS();
	TInt rr = DPlatChunkHw::New(iReadChunk, ivRamPhys, vSize, EMapAttrSupRw | EMapAttrCachedMax);
	if (rr == KErrNone)
		rr = DPlatChunkHw::New(iSecureReadChunk, iSecurevRamPhys, vSize, EMapAttrSupRw | EMapAttrCachedMax);
	NKern::ThreadLeaveCS();
	Kern::Printf("totoro LCD: cached read views %d (%08x, %08x)", rr, iReadChunk ? iReadChunk->LinearAddress() : 0,
				 iSecureReadChunk ? iSecureReadChunk->LinearAddress() : 0);
#endif

	//width and height set by reading board model
	iVideoInfo.iSizeInPixels.iWidth  = width;
	iVideoInfo.iSizeInPixels.iHeight = height;
#ifdef SYBORG_FB_N95
	// N95 hack H-lcd-native-landscape (docs/hacks.md): the N95 panel is natively landscape and
	// wsini.ini gets the 240x320 portrait UI through rotation 270, which the display controller
	// performs. So HAL reports the native landscape size (320x240); the frame buffer holds the
	// picture in the current rotation with 1280-byte lines (as the device's DisplayDriver ctl 31
	// and HAL line offset), and the Syborg fb rotates it onto the portrait screen.
	if (width < height)
		{
		iVideoInfo.iSizeInPixels.iWidth  = height;
		iVideoInfo.iSizeInPixels.iHeight = width;
		TInt t = twipsW; twipsW = twipsH; twipsH = t;
		}
#endif

	//offset between lines depends on width of screen
	iVideoInfo.iOffsetBetweenLines = width*4;
#ifdef SYBORG_FB_N95
	iVideoInfo.iOffsetBetweenLines = n95Line*4;
#endif

	iVideoInfo.iDisplayMode = KConfigLcdDisplayMode;
	iVideoInfo.iOffsetToFirstPixel = KConfigOffsetToFirstPixel;
	
	iVideoInfo.iIsPalettized = KConfigIsPalettized;
	iVideoInfo.iBitsPerPixel = KConfigBitsPerPixel;
	iVideoInfo.iSizeInTwips.iWidth = twipsW;
	iVideoInfo.iSizeInTwips.iHeight = twipsH;
	iVideoInfo.iIsMono = KConfigIsMono;
	iVideoInfo.iVideoAddress = (TInt)pV;
	iVideoInfo.iIsPixelOrderLandscape = KConfigPixelOrderLandscape;
	iVideoInfo.iIsPixelOrderRGB = KConfigPixelOrderRGB;

	iSecureVideoInfo = iVideoInfo;
	iSecureVideoInfo.iVideoAddress = (TInt)pV2;
#ifdef SYBORG_FB_N95
	Kern::Printf("SYBLCD: video lin %08x phys %08x, secure lin %08x phys %08x", pV, ivRamPhys, pV2, iSecurevRamPhys);
	Kern::Printf("totoro LCD: screen %dx%d (HAL %dx%d, %d-byte lines) %s on the %dx%d panel",
				 ScreenW, ScreenH, iVideoInfo.iSizeInPixels.iWidth, iVideoInfo.iSizeInPixels.iHeight,
				 iVideoInfo.iOffsetBetweenLines, ScreenW == KTotoroLcdWidth ? "1:1" : "scaled", KTotoroLcdWidth,
				 KTotoroLcdHeight);
	FbProbeStart((TUint32*)pV, n95Line * n95Line);
#endif
	
	return KErrNone;
}


TInt DLcdPowerHandler::SetDisplayMode(TInt aMode)
{
#ifdef SYBORG_FB_N95
  Kern::Printf("SYBLCD: set display mode %d", aMode);
#endif
  if(aMode < 0 || aMode >= KConfigLcdNumberOfDisplayModes)
	return KErrArgument;

  // store the current mode
  iVideoInfo.iDisplayMode = aMode;

  // store the current mode for secure screen
  iSecureVideoInfo.iDisplayMode = aMode;

  return KErrNone;
}

TInt DLcdPowerHandler::HalFunction(TInt aFunction, TAny* a1, TAny* a2)
{
  TInt r=KErrNone;
  switch(aFunction)
	{
	case EDisplayHalScreenInfo:
	  {
		TPckgBuf<TScreenInfoV01> vPckg;
		ScreenInfo(vPckg());
		Kern::InfoCopy(*(TDes8*)a1,vPckg);
		break;
	  }
	case EDisplayHalWsRegisterSwitchOnScreenHandling:
	  {
		iWsSwitchOnScreen=(TBool)a1;
		break;
	  }
	case EDisplayHalWsSwitchOnScreen:
	  {
		WsSwitchOnScreen();
		break;
	  }
	case EDisplayHalModeCount:
	  {
		TInt ndm = KConfigLcdNumberOfDisplayModes;
		kumemput32(a1, &ndm, sizeof(ndm));
		break;
	  }
	case EDisplayHalSetMode:
	  {
		__KTRACE_OPT(KEXTENSION,Kern::Printf("EDisplayHalSetMode"));
		__SECURE_KERNEL(
						if(!Kern::CurrentThreadHasCapability(ECapabilityMultimediaDD,__PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EDisplayHalSetMode")))
						return KErrPermissionDenied;
						)
		  r = SetDisplayMode((TInt)a1);
		break;
	  }
	case EDisplayHalMode:
	  {
		kumemput32(a1, &iVideoInfo.iDisplayMode, sizeof(iVideoInfo.iDisplayMode));
		r = KErrNone;
		break;
	  }
	case EDisplayHalSetPaletteEntry:
	  {
		__SECURE_KERNEL(
						if(!Kern::CurrentThreadHasCapability(ECapabilityMultimediaDD,__PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EDisplayHalSetPaletteEntry")))
						return KErrPermissionDenied;
						)
		  r = KErrNotSupported;
		break;
	  }
	case EDisplayHalPaletteEntry:
	  {
		TInt entry;
		kumemget32(&entry, a1, sizeof(TInt));
		r = KErrNotSupported;
		break;
	  }
	case EDisplayHalSetState:
	  {
		__SECURE_KERNEL(
						if(!Kern::CurrentThreadHasCapability(ECapabilityPowerMgmt,__PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EDisplayHalSetState")))
						return KErrPermissionDenied;
						)
		  if((TBool)a1)
			WsSwitchOnScreen();
		  else
			WsSwitchOffScreen();
		break;
	  }
	case EDisplayHalState:
	  {
		kumemput32(a1, &iDisplayOn, sizeof(TBool));
		break;
	  }
	case EDisplayHalColors:
	  {
		TInt mdc = 1<<24;
		kumemput32(a1, &mdc, sizeof(mdc));
		break;
	  }
	case EDisplayHalCurrentModeInfo:
	  {
		TPckgBuf<TVideoInfoV01> vPckg;
		r = GetCurrentDisplayModeInfo(vPckg(), (TBool)a2);
		if(KErrNone == r)
		  Kern::InfoCopy(*(TDes8*)a1,vPckg);
		break;
	  }
	case EDisplayHalSpecifiedModeInfo:
	  {
		TPckgBuf<TVideoInfoV01> vPckg;
		TInt mode;
		kumemget32(&mode, a1, sizeof(mode));
		r = GetSpecifiedDisplayModeInfo(mode, vPckg());
		if(KErrNone == r)
		  Kern::InfoCopy(*(TDes8*)a2,vPckg);
		break;
	  }	
	case EDisplayHalSecure:
	  {
		kumemput32(a1, &iSecureDisplay, sizeof(TBool));
		break;
	  }
	case EDisplayHalSetSecure:
	  {
		__SECURE_KERNEL(
						if(!Kern::CurrentThreadHasCapability(ECapabilityMultimediaDD,__PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EDisplayHalSetSecure")))
						return KErrPermissionDenied;
						)
		  SwitchDisplay((TBool)a1);
		break;
	  }
	default:
	  {
		r = KErrNotSupported;
		break;
	  }			
	}
  return r;
}

TInt DLcdPowerHandler::Create()
{
	iDfcQ = Kern::DfcQue0();	// use low priority DFC queue for this driver 

	iPortAddr = KHwBaseLcdc;

	AllocateFrameBuffer();
	TInt r = Kern::AddHalEntry(EHalGroupDisplay,DoHalFunction,this);
	if(r != KErrNone)
	  return r;

	iPowerUpDfc.SetDfcQ(iDfcQ);
	iRefreshDfc.SetDfcQ(iDfcQ);
	iPowerDownDfc.SetDfcQ(iDfcQ);
	iMsgQ.SetDfcQ(iDfcQ);
	iMsgQ.Receive();

	Add();
	DisplayOn();
#ifdef SYBORG_FB_N95
	VsyncStart();
#endif

	return KErrNone;
}

DECLARE_STANDARD_EXTENSION()
{
  TInt r = KErrNoMemory;
  DLcdPowerHandler* pH=new DLcdPowerHandler;
  if(pH)
	r = pH->Create();
  
  return r;
}
