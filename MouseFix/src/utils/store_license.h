#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Store license state. The app fails OPEN: anything it cannot determine
   cleanly runs as the full version, so a user is never locked out by a
   licensing hiccup (offline, sideloaded build, query failure). */
typedef enum
{
	STORE_LICENSE_UNKNOWN = 0,  /* no package identity / query failed -> full */
	STORE_LICENSE_FULL,         /* purchased, or active and not a trial */
	STORE_LICENSE_TRIAL,        /* active time-limited trial */
	STORE_LICENSE_EXPIRED       /* trial over, not purchased */
} StoreLicenseState;

typedef struct
{
	StoreLicenseState state;
	int days_remaining;         /* valid only when state == STORE_LICENSE_TRIAL */
} StoreLicenseInfo;

/* Map a successful license read to a state. Pure so the unit test can cover
   it without talking to the Store. */
static inline StoreLicenseState store_license_map(bool is_active, bool is_trial)
{
	if (!is_active)
		return STORE_LICENSE_EXPIRED;
	if (is_trial)
		return STORE_LICENSE_TRIAL;
	return STORE_LICENSE_FULL;
}

/* Resolve a query outcome to a state, keeping the unknown path distinct so
   the test can cover the "unknown" mapping too. */
static inline StoreLicenseState store_license_resolve(bool query_ok, bool is_active, bool is_trial)
{
	if (!query_ok)
		return STORE_LICENSE_UNKNOWN;
	return store_license_map(is_active, is_trial);
}

/* The Store license is read once at startup. If the single query has not
   answered within the timeout, the app stops waiting for it: the state stays
   UNKNOWN (fail-open full) and a late result may still replace it.

   The watch is the state machine behind that timeout. Production drives it
   from the real WM_TIMER case 3 (begin at request, give up on timeout, end on
   the posted result), so the unit test pins the code the app actually runs
   instead of a helper nobody calls. */
typedef struct
{
	bool pending;
	uint64_t started_ms;
} StoreQueryWatch;

static inline void store_query_watch_begin(StoreQueryWatch *watch, uint64_t now_ms)
{
	watch->pending = true;
	watch->started_ms = now_ms;
}

static inline void store_query_watch_end(StoreQueryWatch *watch)
{
	watch->pending = false;
}

static inline bool store_query_watch_should_give_up(const StoreQueryWatch *watch,
                                                    uint64_t now_ms,
                                                    uint64_t timeout_ms)
{
	return watch->pending && (now_ms - watch->started_ms) >= timeout_ms;
}

#ifdef __cplusplus
extern "C" {
#endif

/* Query the Store license. Blocks until the async call returns, so call it
   from a worker thread. Never fails hard: any error yields UNKNOWN. */
void store_license_query(StoreLicenseInfo *out);

/* True when the process runs with an MSIX package identity (installed from the
   Store). Source, portable and sideloaded-unpackaged runs have none, so copy
   that promises a StartupTask ("it starts with Windows") must not be used. */
bool store_license_has_package_identity(void);

#ifdef __cplusplus
}
#endif
