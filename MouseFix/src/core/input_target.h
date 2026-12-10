#pragma once

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

/* How long a cached target integrity level stays valid. The hook path must
   stay fast, so a resolved level is reused for one second and then re-read. */
#define INPUT_TARGET_CACHE_TTL_MS 1000

/* Drops every cached level, including the cached own-process level. */
void input_target_reset_cache(void);

/* Overrides the clock used by the cache. Pass NULL to restore GetTickCount64.
   Tests use a fake clock so expiry is deterministic. */
void input_target_set_clock(uint64_t (*now_ms)(void));

/* Records a target process's integrity level as read at now_ms. */
void input_target_cache_store(DWORD pid, DWORD level, uint64_t now_ms);

/* True when the cache holds an entry for pid that has not outlived the TTL.
   On a hit *level receives the cached level. */
bool input_target_cache_lookup(DWORD pid, uint64_t now_ms, DWORD *level);

/* True when input can be injected into the window that will receive the
   release. A false result is the safe answer: pass the physical release. */
bool input_target_allows_injection(LONG screen_x, LONG screen_y);

/* Integrity levels are compared by their numeric mandatory RID. A target may
   be equal to or lower than the current process for SendInput to succeed. */
static inline bool input_target_level_allowed(DWORD current_level, DWORD target_level)
{
    return current_level != 0 && target_level != 0 && target_level <= current_level;
}
