#include "store_license.h"

#include <windows.h>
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
static bool has_package_identity()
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

	if (!has_package_identity())
		return;

	try
	{
		init_apartment(apartment_type::multi_threaded);
		out->state = query_impl(&out->days_remaining);
	}
	catch (...)
	{
		out->state = STORE_LICENSE_UNKNOWN;
		out->days_remaining = 0;
	}
}
