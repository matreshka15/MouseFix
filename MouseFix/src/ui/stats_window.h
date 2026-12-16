#pragma once

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

#include "../core/debouncer.h"
#include "../core/mouse_hook.h"

/* The compact native interception-statistics window from Spec §5 (1.0.15).
   All of its text lives in standard STATIC/BUTTON controls so screen readers
   can read it; only the composition bar and the 1px separators are painted
   directly (Spec §9). The window copies the snapshot it is given, so the
   caller does not need to keep it alive; the optional reset callback returns
   a fresh snapshot that the window renders in place without closing. */

typedef struct
{
    /* Current session total (debouncer's per-run block count). */
    uint32_t session_total;
    /* Persisted total from g_app.cumulative_blocks; a reset never changes it. */
    uint64_t cumulative_total;
    /* DebounceBlockType order: bounce, drag, wheel. */
    uint32_t type_counts[DEBOUNCE_BLOCK_TYPE_COUNT];
    /* MouseButton order: left, right, middle, X1, X2, wheel. */
    uint32_t button_counts[MOUSE_BUTTON_COUNT];
    /* Filtering can be paused while the trial is expired; shown in no text,
       kept so a future row can report it without another snapshot change. */
    bool filtering_enabled;
} StatsSnapshot;

/* Reset the session counters and fill next with the refreshed snapshot. The
   window keeps its text and bar in sync with next. Returning false means the
   reset did not happen and the window keeps showing the current snapshot. */
typedef bool (*StatsResetFn)(void *ctx, StatsSnapshot *next);

/* Show the window modally (local message loop, WM_QUIT re-posted to the outer
   loop). The title-bar close button and Esc both close it. The snapshot is
   copied before the call returns, so it does not need to outlive the call.
   on_reset/ctx may be NULL: the reset button is then hidden. owner is the main
   MouseFix window. Returns true when the window ran. */
bool stats_window_show(HWND owner, const StatsSnapshot *snapshot, StatsResetFn on_reset, void *ctx);

/* Bring an already-open statistics window to the foreground (Spec §6). The
   tray menu stays usable while the window's modal loop runs, so a second
   Stats command must not open a duplicate: restore it if minimized, then make
   it foreground. Returns false when no statistics window is open. */
bool stats_window_focus_existing(void);

/* Render snapshot in an already-open statistics window without closing or
   reopening it (Spec §5 D7). The tray Reset command calls this after resetting
   the counters; the window copies the snapshot and repaints in place before
   this function returns. A NULL snapshot or no open window is a no-op. */
void stats_window_refresh_if_open(const StatsSnapshot *snapshot);
