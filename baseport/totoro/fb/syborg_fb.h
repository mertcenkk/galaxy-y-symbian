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

#ifndef _SYBORG_FB_H
#define _SYBORG_FB_H

#include <videodriver.h>
#include <nkern.h>
#include <kernel.h>
#include <kpower.h>
#include <system.h>


_LIT(KLitLcd,"SYBORG_FB");

// totoro: 3.0" 240x320 TFT, about 45.7 x 61.0 mm (1 mm = 56.7 twips)
const TInt	KConfigLcdWidthInTwips     = 2592;
const TInt	KConfigLcdHeightInTwips    = 3456;
const TInt	KTotoroLcdWidth            = 240;
const TInt	KTotoroLcdHeight           = 320;
// Frame check period in nanokernel ticks (977 us): board config lcd.fps (default 30) while the
// picture changes, KTotoroRefreshIdleTicks (about 10/s) after a second without changes
const TInt	KTotoroRefreshTicks        = 102;
const TInt	KTotoroRefreshIdleTicks    = 102;
const TInt	KTotoroDefaultFps          = 30;

const TBool KConfigIsMono              = 0;
const TBool KConfigIsPalettized        = 0;

const TInt  KConfigOffsetToFirstPixel  = 0;

const TBool KConfigPixelOrderRGB       = 0;
const TBool KConfigPixelOrderLandscape = 1;
// qembian: mode layout overridable for the N95 hybrid (N95 HAL modes: 0 = EColor64K, 1 = EColor16MU)
#ifndef SYBORG_FB_DISPLAY_MODE
#define SYBORG_FB_DISPLAY_MODE 2
#endif
#ifndef SYBORG_FB_NUM_MODES
#define SYBORG_FB_NUM_MODES 3
#endif
const TInt  KConfigLcdDisplayMode       = SYBORG_FB_DISPLAY_MODE;


const TInt  KConfigLcdNumberOfDisplayModes = SYBORG_FB_NUM_MODES;


// qembian: bits per pixel reported through HAL (the device always runs at 32 bpp).
// 24 = stock behaviour; the N95 hybrid builds lcd_n95 with 32 so its screen driver selects EColor16MU.
#ifndef SYBORG_FB_REPORTED_BPP
#define SYBORG_FB_REPORTED_BPP 24
#endif
const TInt  KConfigBitsPerPixel        = SYBORG_FB_REPORTED_BPP;




class DLcdPowerHandler : public DPowerHandler
{
public: // from DPowerHandler
  void PowerDown(TPowerState);
  void PowerUp();
public:	// to prevent a race condition with WServer trying to power up/down at the same time
  void PowerUpDfc();
  void PowerDownDfc();
public:
  DLcdPowerHandler();
  TInt Create();
  void DisplayOn();
  void DisplayOff();
  TInt HalFunction(TInt aFunction, TAny* a1, TAny* a2);

  void PowerUpLcd(TBool aSecure);
  void PowerDownLcd();

  void ScreenInfo(TScreenInfoV01& aInfo);
  void WsSwitchOnScreen();
  void WsSwitchOffScreen();
  void HandleMsg(TMessageBase* aMsg);
  void SwitchDisplay(TBool aSecure);
  // totoro: the panel keeps its own GRAM, so frames are pushed by LCDC PIO
  static void RefreshDfcFn(TAny* aPtr);
  TBool PushFrame();				// the refresh timer's check
  TBool PushLocked(TBool aSync, TInt aX0, TInt aY0, TInt aX1, TInt aY1);
  TBool PushFrameBody(TBool aSync, TInt aX0, TInt aY0, TInt aX1, TInt aY1);
  DMutex* iPushLock;		// one push at a time: the timer's and WSERV's (synchronous, via the variant)
  TUint32 iLastSyncUs;		// last synchronous update from WSERV
  TBool ComposeFrame(TInt aX0, TInt aY0, TInt aX1, TInt aY1);
  TBool ComposeFiltered(TInt aX0, TInt aY0, TInt aX1, TInt aY1);	// lcd.filter: 360x640, 3x2 -> 2 blend
  TUint32 iLastFullScanUs;
  TInt iPrevX0, iPrevY0, iPrevX1, iPrevY1;	// the last dirty box, read once more at the next check
  TBool iPrevDirty;	// a full compare once a second catches drawing WSERV did not report
  TBool DmaPending();
  void DmaStart();
  void DmaFinish();
  void DmaBuildList();
  NTimer iRefreshTimer;
  DPlatChunkHw* iReadChunk;		// kernel-only cached views of the two frame buffers, for reading
  DPlatChunkHw* iSecureReadChunk;
  TLinAddr iActiveRead;
  TUint32* iShadow;			// the panel picture (240x320 words, cached): what the panel shows
  TPhysAddr iShadowPhys;	// physically contiguous, for the DMA; its list items follow it
  DPlatChunkHw* iShadowChunk;
  TUint32* iLli;			// PL080 list items (src, dst, next, control) after the shadow
  TPhysAddr iLliPhys;
  TInt iLliCount;
  DPlatChunkHw* iDmacChunk;
  TLinAddr iDmac;			// DMA controller registers (0x08020000)
  TBool iUseDma;			// board config lcd.dma (default 1); 0 or a failure: CPU writes
  TBool iDmaBusy;			// a frame is on its way to the panel
  TUint32 iDmaStartUs;
  TBool iForceSend;			// send the next frame even if unchanged
  TInt iQuietChecks;		// checks since the picture last changed
  TInt iFastTicks;			// check period while it changes (lcd.fps)
  TBool iFifoPerWord;		// LCDC FIFO half flag unusable: poll FULL before every word
  TDfc iRefreshDfc;
  TBool iRefreshOn;
  TLinAddr iActiveLin;
  TUint32 iFrames;

private:
  TInt GetCurrentDisplayModeInfo(TVideoInfoV01& aInfo, TBool aSecure);
  TInt GetSpecifiedDisplayModeInfo(TInt aMode, TVideoInfoV01& aInfo);
  TInt SetDisplayMode(TInt aMode);
  TInt AllocateFrameBuffer();

  TBool iDisplayOn;
  DPlatChunkHw* iChunk;
  DPlatChunkHw* iSecureChunk;
  TBool iWsSwitchOnScreen;
  TBool iSecureDisplay;

public:
  TDfcQue* iDfcQ;
  TMessageQue iMsgQ;					// to prevent a race condition with Power Manager trying to power up/down at the same time
  TDfc iPowerUpDfc;
  TDfc iPowerDownDfc;

private:
  TVideoInfoV01 iVideoInfo;
  TVideoInfoV01 iSecureVideoInfo;
  NFastMutex iLock;
  TPhysAddr ivRamPhys;
  TPhysAddr iSecurevRamPhys;

public:
  TLinAddr iPortAddr;

enum {
    FB_ID               = 0,
    FB_BASE             = 1,
    FB_HEIGHT           = 2,
    FB_WIDTH            = 3,
    FB_ORIENTATION      = 4,
    FB_BLANK            = 5,
    FB_INT_MASK         = 6,
    /* begin new interface */
    FB_INTERRUPT_CAUSE  = 7,
    FB_BPP              = 8,
    FB_COLOR_ORDER      = 9,
    FB_BYTE_ORDER       = 10,
    FB_PIXEL_ORDER      = 11,
    FB_ROW_PITCH        = 12,
    FB_ENABLED          = 13,
    FB_PALETTE_START    = 0x400 >> 2,
    FB_PALETTE_END   = FB_PALETTE_START+256-1,
    /* end new interface */
};

#define FB_INT_VSYNC            (1U << 0)
#define FB_INT_BASE_UPDATE_DONE (1U << 1)

};

#endif
