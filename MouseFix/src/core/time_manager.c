#include "time_manager.h"
#include <windows.h>

// Initialize time manager
bool time_manager_init(TimeManager *manager)
{
	if (!manager)
		return false;

	LARGE_INTEGER freq;
	manager->qpc_available = QueryPerformanceFrequency(&freq) != 0;
	manager->qpc_frequency = manager->qpc_available ? freq.QuadPart : 0;
	manager->initialized = true;
	return true;
}

// Get current time in microseconds
uint64_t time_manager_get_current_time(const TimeManager *manager)
{
	if (!manager || !manager->initialized)
		return 0;

	if (manager->qpc_available)
	{
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		return time_manager_ticks_to_us((uint64_t)now.QuadPart, (uint64_t)manager->qpc_frequency);
	}

	return GetTickCount64() * 1000;
}