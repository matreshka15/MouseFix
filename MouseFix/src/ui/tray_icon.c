#include "tray_icon.h"
#include "../../menu_ids.h"
#include "../../resource.h"
#include <shellapi.h>
#include <strsafe.h>
#include <commctrl.h>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

/* Every Shell_NotifyIcon call in this file runs on the shell worker thread
   (see tray_icon.h); the UI thread only calls tray_icon_init. */

/* Load the icon on demand: remove/restore after an Explorer restart destroys
   the old handle, and add must put a real icon back. */
static bool tray_icon_ensure_icon(TrayIconManager *manager)
{
	if (!manager)
		return false;

	if (manager->notify_data.hIcon)
		return true;

	return SUCCEEDED(LoadIconMetric(manager->hInstance, MAKEINTRESOURCE(manager->icon_id), LIM_SMALL, &manager->notify_data.hIcon));
}

// Initialize tray icon manager
bool tray_icon_init(TrayIconManager *manager, HWND hwnd, HINSTANCE hInstance, int icon_id)
{
	if (!manager || !hwnd)
		return false;

	manager->hwnd = hwnd;
	manager->hInstance = hInstance;
	manager->icon_id = icon_id;
	manager->added = false;
	manager->shell_notify_icon = Shell_NotifyIconW;

	// Initialize NOTIFYICONDATA
	memset(&manager->notify_data, 0, sizeof(NOTIFYICONDATA));
	manager->notify_data.cbSize = sizeof(NOTIFYICONDATA);
	manager->notify_data.hWnd = hwnd;
	manager->notify_data.uID = icon_id;
	manager->notify_data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
	manager->notify_data.uCallbackMessage = WM_NOTIFYICON;
	manager->notify_data.uVersion = NOTIFYICON_VERSION_4;

	if (!tray_icon_ensure_icon(manager))
		return false;

	// Register taskbar created message
	manager->taskbar_created_msg = RegisterWindowMessage(L"TaskbarCreated");
	return manager->taskbar_created_msg != 0;
}

// Add icon to system tray
bool tray_icon_add(TrayIconManager *manager)
{
	if (!manager || !manager->shell_notify_icon)
		return false;

	if (!tray_icon_ensure_icon(manager))
		return false;

	if (!manager->shell_notify_icon(NIM_ADD, &manager->notify_data))
		return false;

	/* NIM_ADD succeeded, so the shell owns an icon even if SETVERSION fails.
	   Remove it again or the next retry cannot add cleanly. */
	manager->added = true;
	if (!manager->shell_notify_icon(NIM_SETVERSION, &manager->notify_data))
	{
		manager->shell_notify_icon(NIM_DELETE, &manager->notify_data);
		manager->added = false;
		return false;
	}

	return true;
}

// Remove icon from system tray
void tray_icon_remove(TrayIconManager *manager)
{
	if (!manager)
		return;

	if (manager->added && manager->shell_notify_icon)
	{
		manager->shell_notify_icon(NIM_DELETE, &manager->notify_data);
		manager->added = false;
	}

	if (manager->notify_data.hIcon)
	{
		DestroyIcon(manager->notify_data.hIcon);
		manager->notify_data.hIcon = NULL;
	}
}

// Restore icon after explorer crash or screen resolution change
bool tray_icon_restore(TrayIconManager *manager)
{
	if (!manager)
		return false;

	if (manager->added)
		tray_icon_remove(manager);

	return tray_icon_add(manager);
}

// Update tooltip text
bool tray_icon_set_tooltip(TrayIconManager *manager, const wchar_t *tooltip)
{
	if (!manager || !tooltip)
		return false;

	StringCchCopy(manager->notify_data.szTip, ARRAYSIZE(manager->notify_data.szTip), tooltip);

	if (manager->added && manager->shell_notify_icon)
		return manager->shell_notify_icon(NIM_MODIFY, &manager->notify_data) != 0;

	return true;
}

// Show balloon notification
bool tray_icon_show_balloon(TrayIconManager *manager, const wchar_t *title, const wchar_t *text, DWORD info_flags)
{
	if (!manager || !title || !text)
		return false;

	manager->notify_data.uFlags |= NIF_INFO;
	// sizeof() here is bytes, not characters: a long string would overrun.
	StringCchCopy(manager->notify_data.szInfoTitle, ARRAYSIZE(manager->notify_data.szInfoTitle), title);
	StringCchCopy(manager->notify_data.szInfo, ARRAYSIZE(manager->notify_data.szInfo), text);
	manager->notify_data.dwInfoFlags = info_flags;
	// uTimeout shares storage with uVersion; under NOTIFYICON_VERSION_4 the
	// timeout is system-managed, so it must never be written here.

	bool result = false;
	if (manager->added && manager->shell_notify_icon)
		result = manager->shell_notify_icon(NIM_MODIFY, &manager->notify_data) != 0;

	manager->notify_data.uFlags &= ~NIF_INFO;
	return result;
}
