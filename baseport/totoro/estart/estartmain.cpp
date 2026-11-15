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

/*
 *
 * This file starts the HOSTFS local drive mapping
 *
 */

#include <e32std.h>
#include <e32debug.h>
#include <f32file.h>
#include "estart.h"

// totoro: no hostfs on the phone (QEMU-only device)
//#define __ENABLE_HOSTFS

/*!
 * Customised estart class
 */
class TSyborgFSStartup : public TFSStartup
	{
public:
#ifdef __ENABLE_HOSTFS
	virtual void InitHostFS();
#endif
	};
	

#ifdef __ENABLE_HOSTFS

/*
 *
 * Run the Host FS starter program
 *
 */ 
void TSyborgFSStartup::InitHostFS()
	{ 
_LIT(KHostFSMounter, "z:\\sys\\bin\\SVPHOSTFS.EXE");

	RProcess ws;
	TInt r=ws.Create(KHostFSMounter, KNullDesC);
	if (r == KErrNone)
        {
		TRequestStatus stat;
		ws.Rendezvous(stat);
		ws.Resume();
		User::WaitForRequest(stat);		// wait for start or death
		ws.Close();
		}
	}	
#endif


/*!
 * totoro: list the root of a drive to the debug port (log ring), so the SD
 * card's contents can be checked without a working UI. Read-only.
 */
static void TotoroListDriveL(TChar aDrive)
	{
	RFs fs;
	if (fs.Connect() != KErrNone)
		return;
	TVolumeInfo vol;
	TInt drive = 0;
	RFs::CharToDrive(aDrive, drive);
	TInt r = fs.Volume(vol, drive);
	RDebug::Print(_L("totoro estart: drive %c: volume r=%d size %ld free %ld"), (TUint)aDrive, r, vol.iSize, vol.iFree);
	if (r == KErrNone)
		{
		TBuf<4> root;
		root.Append(aDrive);
		root.Append(_L(":\\"));
		CDir* dir = NULL;
		r = fs.GetDir(root, KEntryAttMaskSupported, ESortByName, dir);
		RDebug::Print(_L("totoro estart: %S has %d entries (r=%d)"), &root, dir ? dir->Count() : 0, r);
		for (TInt i = 0; dir && i < dir->Count() && i < 30; i++)
			{
			const TEntry& e = (*dir)[i];
			_LIT(KSlash, "\\");
			const TDesC& sfx = e.IsDir() ? (const TDesC&)KSlash : (const TDesC&)KNullDesC;
			RDebug::Print(_L("totoro estart:   %S%S %d"), &e.iName, &sfx, e.iSize);
			}
		delete dir;
		}
	fs.Close();
	}

static void TotoroListDrive(TChar aDrive)
	{
	// GetDir can leave; ESTART has no cleanup stack at this point (that was
	// E32USER-CBase 69 on the first run)
	CTrapCleanup* tc = CTrapCleanup::New();
	TRAPD(r, TotoroListDriveL(aDrive));
	if (r != KErrNone)
		RDebug::Print(_L("totoro estart: listing %c: left with %d"), (TUint)aDrive, r);
	delete tc;
	}

/*!
 * Estart entry point
 */
GLDEF_C TInt E32Main()
	{
	
	TSyborgFSStartup fsStart;
	fsStart.Init();
	
	fsStart.Run();
	TotoroListDrive('E');
#ifdef __ENABLE_HOSTFS
	fsStart.InitHostFS();
#endif
	fsStart.StartSystem();
			
	fsStart.Close();
	return(0);
	}
