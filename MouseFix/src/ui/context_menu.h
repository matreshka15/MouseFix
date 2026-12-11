#pragma once

#include <windows.h>
#include "../core/debouncer.h"
#include "../utils/store_license.h"

// Quick threshold choices shown in each button submenu.
#define BUTTON_THRESHOLD_COUNT 3

// One quick-threshold value, derived from the preset table so the menu and the
// preset apply path cannot drift. index 0/1/2 selects
// DEBOUNCE_PRESET_STRICT/DEFAULT/OFFICE; returns 0 for an unknown button or
// index. Shared with the WM_COMMAND handler in main.c so the values live in
// one place.
int context_menu_threshold_value(MouseButton button, int index);

// Format the trial label ("Trial: N days left ... Buy full version"). The
// English copy needs more than 32 characters, so callers pass a 64-char buffer
// or larger. Returns false if the text does not fit.
bool context_menu_format_trial_text(wchar_t *out, size_t cap, int days);

// Filtering is inert once the trial has ended: the menu greys the filtering
// controls and the WM_COMMAND guard drops their ids.
bool context_menu_filtering_available(StoreLicenseState state);
bool context_menu_is_filtering_command(UINT id);

// Context menu manager
typedef struct
{
	HMENU menu;
} ContextMenuManager;

// Show context menu at specified position. cumulative_blocks feeds the
// clickable statistics entry (grouped by the user locale).
bool context_menu_show(ContextMenuManager *manager, HWND hwnd, int x, int y, DebounceManager *debounce, const StoreLicenseInfo *license, uint64_t cumulative_blocks);

// Create and populate menu items
bool context_menu_create(ContextMenuManager *manager, DebounceManager *debounce, const StoreLicenseInfo *license, uint64_t cumulative_blocks);

// Destroy context menu
void context_menu_destroy(ContextMenuManager *manager);