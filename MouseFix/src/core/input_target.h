#pragma once

#include <windows.h>
#include <stdbool.h>

/* True when input can be injected into the window that will receive the
   release. A false result is the safe answer: pass the physical release. */
bool input_target_allows_injection(LONG screen_x, LONG screen_y);

/* Integrity levels are compared by their numeric mandatory RID. A target may
   be equal to or lower than the current process for SendInput to succeed. */
static inline bool input_target_level_allowed(DWORD current_level, DWORD target_level)
{
    return current_level != 0 && target_level != 0 && target_level <= current_level;
}
