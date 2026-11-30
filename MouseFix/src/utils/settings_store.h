#pragma once

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include "../core/debouncer.h"

typedef struct
{
    DebounceButtonConfig buttons[MOUSE_BUTTON_COUNT];
    uint64_t cumulative_blocks;
    bool review_prompted;
    bool trial_expired_notified;
} SettingsData;

/* Missing values keep the defaults already present in data. A malformed or
   unreadable value returns false but does not stop other values loading. */
bool settings_load(HKEY key, SettingsData *data);

/* Writes every value it can and keeps the legacy migration value until all
   six per-button Smart Drag values are safely stored. On failure GetLastError
   contains the first error. */
bool settings_save(HKEY key, const SettingsData *data);
