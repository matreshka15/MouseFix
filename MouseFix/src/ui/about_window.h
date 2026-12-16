#pragma once

#include <stdbool.h>
#include <windows.h>

/* The compact native "About MouseFix" window from Spec §4 (1.0.15). All of its
   text lives in standard STATIC/BUTTON controls so screen readers can read it;
   ui_theme only supplies the font, colors, background, rounded corners, the
   InputBox-style local modal loop and the clipboard. The window owns no state:
   the caller passes the already-formatted version and trial lines and runs the
   action returned after the window closes. */

typedef struct
{
    /* LOC_ABOUT_VERSION_FMT rendered by ui_format_version_line. */
    const wchar_t *version_line;
    /* Trial/expired line; NULL hides the extra line (full or unknown license). */
    const wchar_t *trial_line;
    /* Gate for the store button, appended after trial_line: true creates the
       three-button row (copy, issues, store), false the two-button row (copy,
       issues, right-aligned). The caller sets it only for the trial/expired
       license states, so full/unknown users get no store entry point. */
    bool show_store;
} AboutWindowInfo;

typedef enum
{
    ABOUT_ACTION_NONE = 0,
    ABOUT_ACTION_COPY_DIAGNOSTICS,
    ABOUT_ACTION_EMAIL_FEEDBACK,
    /* Only possible when AboutWindowInfo.show_store created the button. */
    ABOUT_ACTION_OPEN_STORE
} AboutAction;

/* Show the window modally (local message loop, WM_QUIT re-posted to the outer
   loop) and return the action the user picked. ✕ and Esc both close with
   ABOUT_ACTION_NONE. The caller keeps the strings in AboutWindowInfo alive for
   the duration of the call. owner is the main MouseFix window. */
AboutAction about_window_show(HWND owner, const AboutWindowInfo *info);

/* Bring an already-open About window to the foreground (Spec §6). The tray
   menu stays usable while the window's modal loop runs, so a second About
   command must not open a duplicate: restore it if minimized, then make it
   foreground. Returns false when no About window is open. */
bool about_window_focus_existing(void);
