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
* NTT Docomo, Inc : BUG 1296
*
* Description:
*
*/

/**
 * @file
 * @internalTechnology
 *
 * The highrestimer.h header file defines how to access the high resoltion
 * timer, if one is supported.  This file is used by default if the variant does
 * not export one to \epoc32\include\nkern. 
 */

#ifndef __HIGHRESTIMER_H__
#define __HIGHRESTIMER_H__
//
// Copyright (c) 2008 Symbian Ltd. All rights reserved.
//

#include <syborg.h>

/**
 * Macro indicating that a high resolution timer is supported.
 */
#define HAS_HIGH_RES_TIMER

/**
 * Assembler macro to get the the current value of the high res timer and place
 * it in the specified register.
 * Reads the 32-bit value from a free-running counter that represents the current time. 
 * Syborg timers have 'microsecond resolution'. NB. This value comes from the host clock
 * and so there is a good chance that the kernels tick based notion of time (elapsed) and that
 * measured by the free running timer will get out of kilter. This affects t_cputime from e32test
 * amongst other things.
 */
// qembian: the fast counter is the RTC's 32768 Hz COUNT32K register (word 5), one read. The N95
// user side (its hal.dll) reports EFastCounterFrequency = 32768 regardless of the kernel, so the
// counter must run at that rate (was: LATCH=1 then DATA_LOW, a 1 MHz counter, which made
// FastCounter-paced apps run unthrottled).
#define GET_HIGH_RES_TICK_COUNT(Rd)						         \
  asm("ldr "#Rd", =%a0"               : : "i" (KHwBaseGpt + 0x0C)); \
  asm("ldr "#Rd", ["#Rd", #%a0]"      : : "i" (0));

/**
 * The frequency of the timer in Hz.
 * totoro: GPT channel 0, 32 kHz slow clock, free-running from 0xFFFFFFFF
 * (started in the bootstrap, DoInitialiseHardware). Matches the 32768 Hz
 * fast counter the S60 hal.dll expects (qembian H-fastcounter-32k).
 */
const TInt KHighResTimerFrequency = 32768;

/**
 * totoro: the GPT counts DOWN, so HIGH_RES_TIMER_COUNTS_UP is not defined.
 */

#endif  // __HIGHRESTIMER_H__
