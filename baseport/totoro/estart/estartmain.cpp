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
#include <f32dbg.h>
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

/*!
 * totoro: write test, only when the drive is writable (an allowlisted card).
 * Writes a header and 100000 pattern bytes (many sectors, partial last one),
 * reads the file back and compares every byte. The file stays on the card.
 */
static void TotoroWriteTestL(TChar aDrive)
	{
	RFs fs;
	User::LeaveIfError(fs.Connect());
	CleanupClosePushL(fs);
	TInt drive = 0;
	RFs::CharToDrive(aDrive, drive);
	TDriveInfo di;
	User::LeaveIfError(fs.Drive(di, drive));
	if (di.iMediaAtt & KMediaAttWriteProtected)
		{
		RDebug::Print(_L("totoro estart: %c: is write-protected, no write test"), (TUint)aDrive);
		CleanupStack::PopAndDestroy(&fs);
		return;
		}
	TVolumeInfo vol;
	TInt waited = 0;		// (kept in the log line; the free count is known at mount)
	fs.Volume(vol, drive);
	RDebug::Print(_L("totoro estart: write test: free %ld after %d s"), vol.iFree, waited);
	TBuf<32> name;
	name.Append(aDrive);
	name.Append(_L(":\\TOTORO_RW.TXT"));
	const TInt KPattern = 100000;
	_LIT8(KHeader, "Written by Symbian EKA2 on Samsung GT-S5360 (totoro), symbian-s5360 E5 write test.\r\nPattern: byte i = (i * 7 + 3) & 0xFF for the 100000 bytes after this line.\r\n");
	HBufC8* buf = HBufC8::NewLC(KHeader().Length() + KPattern);
	TPtr8 p = buf->Des();
	p.Copy(KHeader);
	for (TInt i = 0; i < KPattern; i++)
		p.Append((TUint8)((i * 7 + 3) & 0xFF));

	RFile f;
	TInt r = f.Replace(fs, name, EFileWrite);
	RDebug::Print(_L("totoro estart: write test: create %S r=%d"), &name, r);
	User::LeaveIfError(r);
	r = f.Write(p);
	TInt r2 = f.Flush();
	f.Close();
	RDebug::Print(_L("totoro estart: write test: wrote %d bytes r=%d flush=%d"), p.Length(), r, r2);
	User::LeaveIfError(r);

	HBufC8* back = HBufC8::NewLC(p.Length());
	TPtr8 q = back->Des();
	User::LeaveIfError(f.Open(fs, name, EFileRead));
	r = f.Read(q);
	f.Close();
	TInt firstDiff = -1;
	for (TInt i = 0; i < p.Length() && i < q.Length(); i++)
		if (p[i] != q[i]) { firstDiff = i; break; }
	_LIT(KMatch, "MATCH");
	_LIT(KMismatch, "MISMATCH");
	const TDesC& verdict = (q.Length() == p.Length() && firstDiff < 0) ? (const TDesC&)KMatch : (const TDesC&)KMismatch;
	RDebug::Print(_L("totoro estart: write test: read back %d bytes r=%d, %S"), q.Length(), r, &verdict);
	if (firstDiff >= 0)
		RDebug::Print(_L("totoro estart: write test: first difference at byte %d"), firstDiff);
	// Mark the volume clean (FSInfo + FAT clean bit) now: these runs end in a
	// watchdog reset, not an orderly dismount, and a dirty FAT32 volume makes
	// the next mount rescan the FAT instead of trusting FSInfo.
	r = fs.FinaliseDrive(drive, RFs::EFinal_RW);
	RDebug::Print(_L("totoro estart: write test: FinaliseDrive(EFinal_RW) r=%d"), r);
	CleanupStack::PopAndDestroy(3, &fs);	// back, buf, fs
	}

static void TotoroListDrive(TChar aDrive)
	{
	// GetDir can leave; ESTART has no cleanup stack at this point (that was
	// E32USER-CBase 69 on the first run)
	CTrapCleanup* tc = CTrapCleanup::New();
	TRAPD(w, TotoroWriteTestL(aDrive));
	if (w != KErrNone)
		RDebug::Print(_L("totoro estart: write test left with %d"), w);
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
	TotoroListDrive('Y');
#ifdef __ENABLE_HOSTFS
	fsStart.InitHostFS();
#endif
	fsStart.StartSystem();
			
	fsStart.Close();
	return(0);
	}
