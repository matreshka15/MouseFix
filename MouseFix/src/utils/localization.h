#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

/* UI strings. Language follows the Windows display language:
   Simplified Chinese gets Chinese, everything else gets English. */
typedef enum
{
    LOC_ENABLE,
    LOC_LEFT_FMT,
    LOC_RIGHT_FMT,
    LOC_MIDDLE_FMT,
    LOC_X1_FMT,
    LOC_X2_FMT,
    LOC_WHEEL_FMT,
    LOC_CUSTOM,
    LOC_DISABLE_ALL,
    LOC_ENABLE_ALL,
    LOC_SMART_DRAG,
    LOC_RESET_STATS,
    LOC_PRESET_DEFAULT,
    LOC_PRESET_OFFICE,
    LOC_PRESET_STRICT,
    LOC_PRESETS,
    LOC_EXIT,
    LOC_SET_THRESHOLD,
    LOC_ENTER_THRESHOLD_FMT,
    LOC_OK,
    LOC_CANCEL,
    LOC_ALREADY_RUNNING,
    LOC_ALREADY_RUNNING_TEXT,
    LOC_ERR_HOOK,
    LOC_ERR_INIT,
    LOC_INVALID_THRESHOLD,
    LOC_ERR_MUTEX,
    LOC_ERR_CLASS,
    LOC_ERR_WINDOW,
    LOC_ERR_UNEXPECTED,
    LOC_TOOLTIP,
    LOC_FIRST_RUN_TITLE,
    LOC_FIRST_RUN_TEXT,
    LOC_FIRST_RUN_TEXT_PORTABLE,
    LOC_BTN_LEFT,
    LOC_BTN_RIGHT,
    LOC_BTN_MIDDLE,
    LOC_BTN_X1,
    LOC_BTN_X2,
    LOC_BTN_WHEEL,
    LOC_ABOUT_COPYRIGHT,
    LOC_ABOUT_EMAIL_FEEDBACK,
    LOC_LINK_OPEN_FAILED,
    LOC_TRIAL_DAYS_LEFT,
    LOC_TRIAL_EXPIRED_MENU,
    LOC_TRIAL_EXPIRED_TITLE,
    LOC_TRIAL_EXPIRED_TEXT,
    LOC_REVIEW_TITLE,
    LOC_REVIEW_TEXT,
    LOC_REVIEW_RATE,
    LOC_REVIEW_LATER,
    LOC_SETTINGS_SAVE_FAILED,
    LOC_SETTINGS_READ_FAILED_TITLE,
    LOC_SETTINGS_READ_FAILED_TEXT,
    LOC_TRIAL_RESTART_HINT,
    LOC_FILTERING_PAUSED,
    LOC_TOOLTIP_TRIAL_ENDED,
    LOC_ALREADY_RUNNING_ELEVATED,
    LOC_ALREADY_EXITING,
    /* About and statistics UI (1.0.15, design spec section 10). New ids are
       appended so the existing numeric values stay stable; the English and
       Chinese tables must list every entry in this exact order. */
    LOC_ABOUT_MENU,
    LOC_ABOUT_WINDOW_TITLE,
    LOC_ABOUT_VERSION_FMT,
    LOC_ABOUT_CHANNEL_STORE,
    LOC_ABOUT_CHANNEL_PORTABLE,
    LOC_ABOUT_COPY_DIAG,
    LOC_ABOUT_OPEN_STORE,
    LOC_ABOUT_COPY_DONE,
    LOC_ABOUT_COPY_FAILED,
    LOC_STATS_MENU_FMT,
    LOC_STATS_TITLE,
    LOC_STATS_SESSION_LABEL,
    LOC_STATS_CUMULATIVE_FMT,
    LOC_STATS_WHY,
    LOC_STATS_TYPE_BOUNCE,
    LOC_STATS_TYPE_BOUNCE_DESC,
    LOC_STATS_TYPE_DRAG,
    LOC_STATS_TYPE_DRAG_DESC,
    LOC_STATS_TYPE_WHEEL,
    LOC_STATS_TYPE_WHEEL_DESC,
    LOC_STATS_KEYS,
    LOC_STATS_RESET,
    LOC_STATS_RESET_NOTE,
    LOC_STATS_EMPTY,
    /* English needs a distinct singular trial label; Chinese reuses the same
       text for both counts, so its two entries are identical. */
    LOC_TRIAL_DAY_LEFT_ONE,
    /* 1.0.15 copy pass (design spec section 3). Appended so existing numeric
       values stay stable; both tables must list them in this exact order. */
    LOC_TRIAL_ENDS_TODAY,
    LOC_THRESHOLD_VALUE_FMT,
    LOC_ERROR_TITLE,
    LOC_ERR_LOGGER_INIT,
    LOC_COUNT
} LocId;

const wchar_t *loc_str(LocId id);
const wchar_t *loc_button_name(int button);

/* Format the trial label for the given number of remaining days. The
   singular/plural/zero choice lives here so no caller repeats it: days <= 0
   returns LOC_TRIAL_ENDS_TODAY (no placeholder, no vararg), exactly one day
   picks LOC_TRIAL_DAY_LEFT_ONE, and every other count uses LOC_TRIAL_DAYS_LEFT.
   Chinese uses the same text for both positive counts. Callers pass a
   64-character buffer or larger; returns false when the text does not fit. */
bool loc_format_trial_text(wchar_t *out, size_t cap, int days);

/* Test hook: 0 = English, 1 = Simplified Chinese, -1 = auto-detect again.
   Production code never calls this; menu strings follow the Windows UI
   language. */
void loc_set_language(int language);
