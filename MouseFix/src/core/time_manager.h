#pragma once

#include <stdbool.h>
#include <stdint.h>

/* QPC ticks to microseconds without overflowing on a long uptime. At 10 MHz,
   the naive ticks * 1e6 overflows around day 10; splitting off the seconds
   keeps it exact for about 580 days of uptime. */
static inline uint64_t time_manager_ticks_to_us(uint64_t ticks, uint64_t frequency)
{
    if (frequency == 0)
        return 0;
    return (ticks / frequency) * 1000000ULL + (ticks % frequency) * 1000000ULL / frequency;
}

// Time manager for high-precision timing
typedef struct
{
	bool initialized;
	bool qpc_available;
	int64_t qpc_frequency;
} TimeManager;

// Initialize time manager
bool time_manager_init(TimeManager *manager);

// Get current time
uint64_t time_manager_get_current_time(const TimeManager *manager);