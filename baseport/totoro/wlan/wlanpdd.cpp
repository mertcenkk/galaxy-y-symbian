// totoro (Samsung GT-S5360, symbian-s5360): wlanpdd.pdd placeholder. Original code (MIT).
//
// The 5800's WLAN engine calls User::LoadPhysicalDevice("wlanpdd") before loading wlanldd, and frees
// "wlan.phys" at unload (docs/drivers/wlan-interface.md 1a). Our wlanldd.ldd stand-in needs no PDD (the
// variant owns SDIO1, totoro_wifi.cpp), so this one only has to load under Nokia's factory name.

#include <kernel/kernel.h>
#include <syborg.h>

_LIT(KWlanPddName, "wlan.phys");

class DWlanPdd : public DPhysicalDevice
	{
public:
	virtual TInt Install()
		{
		++TotoroWlanStats()->iPddLoads;			// the engine got past wlanhwinit (WF R report)
		return SetName(&KWlanPddName);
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
	return new DWlanPdd;
	}
