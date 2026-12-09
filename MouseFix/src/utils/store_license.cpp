#include "store_license.h"

#include <windows.h>
#include <objbase.h>
#include <appmodel.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Services.Store.h>

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Services::Store;

/* StoreContext::GetDefault can access-violate outside a packaged process, and
   C++ exceptions cannot catch that. Source-only runs must stay on the UNKNOWN
   fail-open path instead of entering the Store projection at all. */
/* The MTA must live until the process exits: after the one startup query
   thread has returned, WinRT still needs COM, and tearing the MTA down would
   access-violate (0xC0000005) a later Store call. Holding one usage cookie for
   the process lifetime keeps it alive. Never decrement it: process exit
   reclaims it. */
static CO_MTA_USAGE_COOKIE s_mta_cookie = nullptr;

bool store_license_has_package_identity()
{
    UINT32 length = 0;
    LONG result = GetCurrentPackageFullName(&length, NULL);
    return result == ERROR_INSUFFICIENT_BUFFER || result == ERROR_SUCCESS;
}

static StoreLicenseState query_impl(int *days_out)
{
	*days_out = 0;

	StoreContext context = StoreContext::GetDefault();
	StoreAppLicense license = context.GetAppLicenseAsync().get();

	StoreLicenseState state = store_license_map(license.IsActive(), license.IsTrial());

	if (state == STORE_LICENSE_TRIAL)
	{
		TimeSpan remaining = license.TrialTimeRemaining();
		/* TimeSpan::count() is 100ns ticks. Round up so a trial that is nearly
		   over still shows "1 day" instead of "0 days". */
		int64_t seconds = remaining.count() / 10000000;
		int64_t days = seconds / 86400;
		if (seconds % 86400 != 0)
			++days;
		if (days < 0)
			days = 0;
		*days_out = (int)days;
	}

	return state;
}

void store_license_query(StoreLicenseInfo *out)
{
	if (!out)
		return;

	out->state = STORE_LICENSE_UNKNOWN;
	out->days_remaining = 0;

	if (!store_license_has_package_identity())
		return;

	try
	{
		if (!s_mta_cookie)
			CoIncrementMTAUsage(&s_mta_cookie);
		init_apartment(apartment_type::multi_threaded);
		out->state = query_impl(&out->days_remaining);
	}
	catch (...)
	{
		out->state = STORE_LICENSE_UNKNOWN;
		out->days_remaining = 0;
	}
}
