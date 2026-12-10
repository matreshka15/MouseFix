#pragma once

#include <wchar.h>

/* UI strings. Language follows the Windows display language:
   Simplified Chinese gets Chinese, everything else gets English. */
typedef enum
{
    LOC_TOTAL_BLOCKED = 0,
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
    LOC_ABOUT,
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
    LOC_ABOUT_TAGLINE,
    LOC_ABOUT_PRIVACY,
    LOC_ABOUT_STORE,
    LOC_ABOUT_COPYRIGHT,
    LOC_HELP_ISSUES,
    LOC_HELP_EMAIL,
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
    LOC_COUNT
} LocId;

const wchar_t *loc_str(LocId id);
const wchar_t *loc_button_name(int button);

/* Test hook: 0 = English, 1 = Simplified Chinese, -1 = auto-detect again.
   Production code never calls this; menu strings follow the Windows UI
   language. */
void loc_set_language(int language);
