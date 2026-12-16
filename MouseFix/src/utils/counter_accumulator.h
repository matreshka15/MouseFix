#pragma once

#include <stdint.h>

/* Fold the debouncer's current total into the persisted cumulative count.
   "Reset session stats" zeroes the debouncer's own counters but must not lose the
   history the review trigger counts: an observed total that went backwards
   means the user reset, so only the baseline moves and nothing is added.
   Pure so the unit test can pin both the normal and the reset case. */
static inline uint64_t cumulative_blocks_next(uint64_t cumulative,
                                              uint64_t last_seen_logged,
                                              uint64_t observed_total)
{
	if (observed_total >= last_seen_logged)
		return cumulative + (observed_total - last_seen_logged);
	return cumulative;
}
