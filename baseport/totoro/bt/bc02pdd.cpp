// totoro (Samsung GT-S5360, symbian-s5360): BC02_UART1.PDD placeholder. Original code (MIT).
//
// The 5800's Hci.dll calls User::LoadPhysicalDevice("BC02_UART1") before loading BC02.LDD. Our BC02.LDD
// stand-in needs no PDD (the variant owns UART-B, totoro_bt.cpp), so this one only has to load: it
// registers under Nokia's name "BC02.Rap" and refuses to create anything.

#include <kernel/kernel.h>

_LIT(KBc02PddName, "BC02.Rap");

class DBc02Pdd : public DPhysicalDevice
	{
public:
	virtual TInt Install()
		{
		return SetName(&KBc02PddName);
		}
	virtual void GetCaps(TDes8& /*aDes*/) const
		{
		}
	virtual TInt Create(DBase*& /*aChannel*/, TInt /*aUnit*/, const TDesC8* /*aInfo*/, const TVersion& /*aVer*/)
		{
		return KErrNotSupported;
		}
	virtual TInt Validate(TInt /*aUnit*/, const TDesC8* /*aInfo*/, const TVersion& /*aVer*/)
		{
		return KErrNotSupported;
		}
	};

DECLARE_STANDARD_PDD()
	{
	return new DBc02Pdd;
	}
