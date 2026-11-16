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
// clockwise from memory to screen). We draw the turned screen at 1/2 scale on the
// 240x320 panel: 180x320 in the middle, 30-pixel black bars left and right.
// d_display's VSYNC (FB_INT_CAUSE bit 0, EIntFb) is a 60 Hz timer while it asks for it.
// ---------------------------------------------------------------------------
static TInt ScreenW = 360, ScreenH = 640;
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
  // N95 hybrid hack H-lcd-alwayson (docs/hacks.md): log and keep the panel on, so that a
  // display-off request (screen saver, light/power policy) never freezes the picture.
  Kern::Printf("SYBLCD: display off requested (ignored)");
  iDisplayOn = EFalse;
  return;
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

void DLcdPowerHandler::PushFrame()
	{
	const TUint32 base = iPortAddr;
	const TUint32* p = (const TUint32*)iActiveLin;
	const TInt w = KTotoroLcdWidth;
	TInt h = KTotoroLcdHeight;
	if (!p)
		return;
	const TUint32 t0 = TotoroPerfUs();

	SetReg32(KHwBaseSysCfg + KHoSysCfgLcdcAhbClk, 1);
	TBool ok = LcdcCmd(base, 0x2A) &&
		LcdcData(base, 0) && LcdcData(base, 0) &&
		LcdcData(base, (w - 1) >> 8) && LcdcData(base, (w - 1) & 0xFF) &&
		LcdcCmd(base, 0x2B) &&
		LcdcData(base, 0) && LcdcData(base, 0) &&
		LcdcData(base, (h - 1) >> 8) && LcdcData(base, (h - 1) & 0xFF) &&
		LcdcCmd(base, 0x2C);
	if (!ok)
		return;
	SetReg32(base + KHoLcdcCr, Reg32(base + KHoLcdcCr) | KLcdcCrUnpacked888);
	const TInt pitch = iVideoInfo.iOffsetBetweenLines >> 2;
#ifdef SYBORG_FB_N95
	{
	// screen (sx, sy) of ScreenW x ScreenH shows picture (px, py), syborg_fb.c's turn
	const TUint rot = FbReg(KFbRegOrientation) & 3;
	const TInt pw = (rot & 1) ? ScreenH : ScreenW, ph = (rot & 1) ? ScreenW : ScreenH;
	const TInt sw = ScreenW / 2, bar = (w - sw) / 2;	// 180 wide, 30-pixel bars
	for (TInt y = 0; y < h && ok; y++)
		{
		const TInt sy = y * 2;
		for (TInt x = 0; x < w; x++)
			{
			TUint32 c = 0;
			const TInt sx = (x - bar) * 2;
			if (sx >= 0 && sx < ScreenW && sy < ScreenH)
				{
				TInt px, py;
				switch (rot)
					{
				case 0:  px = sx;              py = sy;              break;
				case 1:  px = sy;              py = ph - 1 - sx;     break;
				case 2:  px = pw - 1 - sx;     py = ph - 1 - sy;     break;
				default: px = pw - 1 - sy;     py = sx;              break;
					}
				c = p[py * pitch + px];
				}
			if (!LcdcData(base, c))
				{
				ok = EFalse;
				break;
				}
			}
		}
	h = 0;		// done: skip the 1:1 copy below
	}
#endif
	for (TInt y = 0; y < h && ok; y++)
		{
		const TUint32* line = p + y * pitch;
		for (TInt x = 0; x < w; x++)
			if (!LcdcData(base, line[x]))
				{
				ok = EFalse;
				break;
				}
		}
	for (TInt i = 0; i < KLcdcSpinMax; i++)
		if (Reg32(base + KHoLcdcStatus) & KLcdcStatusFifoEmpty)
			break;
	SetReg32(base + KHoLcdcCr, Reg32(base + KHoLcdcCr) & ~KLcdcCrUnpacked888);
	++iFrames;
	VarCrumb(EVarCrumbFrames, iFrames);
	TUint32 c = KHwBaseScratch + KHoCrumb + 4 * KCrumbLcdUs;
	SetReg32(c, Reg32(c) + (TotoroPerfUs() - t0));
	}

void DLcdPowerHandler::RefreshDfcFn(TAny* aPtr)
	{
	DLcdPowerHandler& h = *(DLcdPowerHandler*)aPtr;
	if (!h.iRefreshOn)
		return;
	h.PushFrame();
	h.iRefreshTimer.OneShot(KTotoroRefreshTicks, h.iRefreshDfc);
	}

void DLcdPowerHandler::PowerUpLcd(TBool aSecure)
{
  iActiveLin = aSecure ? iSecureChunk->LinearAddress() : iChunk->LinearAddress();
  Kern::Printf("totoro LCD: power up, fb lin %08x phys %08x", iActiveLin, aSecure ? iSecurevRamPhys : ivRamPhys);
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
	if (ScreenW < 2 * KTotoroLcdWidth / 3 || ScreenW > 2 * KTotoroLcdWidth || ScreenH != 2 * KTotoroLcdHeight)
		{
		Kern::Printf("totoro LCD: screen %dx%d not drawable at 1/2 scale, using 360x640", ScreenW, ScreenH);
		ScreenW = 360; ScreenH = 640;
		}
	width = ScreenW;
	height = ScreenH;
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
	Kern::Printf("totoro LCD: screen %dx%d (HAL %dx%d, %d-byte lines) at 1/2 scale on the %dx%d panel",
				 ScreenW, ScreenH, iVideoInfo.iSizeInPixels.iWidth, iVideoInfo.iSizeInPixels.iHeight,
				 iVideoInfo.iOffsetBetweenLines, KTotoroLcdWidth, KTotoroLcdHeight);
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
