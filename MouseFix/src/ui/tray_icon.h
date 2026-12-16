#pragma once

#include <windows.h>
#include <stdbool.h>

/* OWNERSHIP: tray_icon_init runs on the UI thread because LoadIconMetric and
   RegisterWindowMessage are process-local and cheap. After shell_worker_init
   only the shell worker calls the other tray_icon_* functions: the UI thread
   owns the low-level mouse hook and must never block on the Shell. */

// Tray icon manager
typedef struct
{
	HWND hwnd;
	NOTIFYICONDATA notify_data;
	UINT taskbar_created_msg;
	HINSTANCE hInstance;
	int icon_id;
	bool added;
	BOOL (WINAPI *shell_notify_icon)(DWORD, PNOTIFYICONDATAW);
} TrayIconManager;

// Initialize tray icon manager
bool tray_icon_init(TrayIconManager *manager, HWND hwnd, HINSTANCE hInstance, int icon_id);

// Add icon to system tray
bool tray_icon_add(TrayIconManager *manager);

// Remove icon from system tray
void tray_icon_remove(TrayIconManager *manager);

// Restore icon after explorer crash
bool tray_icon_restore(TrayIconManager *manager);

// Update tooltip text
bool tray_icon_set_tooltip(TrayIconManager *manager, const wchar_t *tooltip);

// Show balloon notification
bool tray_icon_show_balloon(TrayIconManager *manager, const wchar_t *title, const wchar_t *text, DWORD info_flags);
