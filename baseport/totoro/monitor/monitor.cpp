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
* Description:
*
*/

#include <monitor.h>
#include <system_priv.h>
#include <syborg.h>

// totoro: crash monitor output goes to the scratch-RAM log ring and UART-A.
// After a crash nothing kicks the watchdog, so it resets the phone into
// recovery within KWdtTimeoutS seconds; the dump is then read with
// "kexec_stub log".

static void LogPutc(TUint aChar)
{
  TUint32 hdr = KHwBaseScratch + KHoLogHdr;
  if (Reg32(hdr) != KLogMagic)
    return;
  TUint32 idx = Reg32(hdr + 4);
  *(volatile TUint8*)(KHwBaseScratch + KHoLogData + (idx & (KLogSize - 1))) = (TUint8)aChar;
  SetReg32(hdr + 4, idx + 1);
}

void CrashDebugger::InitUart()
{
}

void CrashDebugger::UartOut(TUint aChar)
{
  LogPutc(aChar);
  for (TInt i = 0; i < 0x10000; i++)
  {
    if (Reg8(KHwBaseUartA + KHoUartLsr) & KUartLsrThre)
    {
      SetReg8(KHwBaseUartA + KHoUartThr, (TUint8)aChar);
      break;
    }
  }
}

TUint8 CrashDebugger::UartIn()
{
  // LSR bit 0 = data ready; blocks (the watchdog ends it)
  while (!(Reg8(KHwBaseUartA + KHoUartLsr) & 0x01))
    ;
  return Reg8(KHwBaseUartA + KHoUartThr);
}

TBool CrashDebugger::CheckPower()
{
	return EFalse;
}
