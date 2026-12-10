#pragma once

#include <windows.h>
#include <stdbool.h>

/* Shared native-window helpers for the 1.0.15 About and statistics windows
   (Spec §8 visual tokens, §9 technical boundaries): the system UI font, text
   roles, the window background brush, DWM rounded corners, centering on the
   monitor under the cursor, the InputBox-style local modal loop and the
   clipboard. Text in those windows still comes from standard STATIC controls;
   ui_theme_apply_text sets the text color and transparent background for
   those STATICs in both windows' WM_CTLCOLORSTATIC handlers (Spec §8/§9). */

/* Text colors from Spec §8: primary COLOR_WINDOWTEXT, secondary #5F5F5F,
   tertiary #787878. */
typedef enum
{
    UI_TEXT_PRIMARY,
    UI_TEXT_SECONDARY,
    UI_TEXT_TERTIARY
} UiTextRole;

/* Create the system message font (the lfMessageFont face) at the requested
   pixel height at 96 DPI, scaled to dpi, with CLEARTYPE_QUALITY. Pass
   FW_NORMAL or FW_SEMIBOLD for weight. The returned HFONT is owned by the
   caller and must be released with DeleteObject(); there is no stock-font
   fallback, so NULL means creation failed and the caller keeps its current
   font. */
HFONT ui_theme_create_font(UINT dpi, int px_at_96, int weight);

/* Pixel width of text in the given font, or 0 for a NULL text, empty text or
   when measurement fails. A NULL font measures with the DC's current font. */
int ui_theme_measure_text(HFONT font, const wchar_t *text);

/* Set the text color for one role and a transparent background on hdc. */
void ui_theme_apply_text(HDC hdc, UiTextRole role);

/* The window background brush (COLOR_WINDOW). This is a system brush: never
   pass it to DeleteObject. */
HBRUSH ui_theme_background_brush(void);

/* Ask DWM for rounded top-level window corners (Windows 11). Returns TRUE when
   DWM accepted the request; failure is expected on Windows 10 and the caller
   should ignore it (the window stays square). */
BOOL ui_theme_enable_rounded_corners(HWND hwnd);

/* Center a window of the given client size on the monitor under the cursor,
   using that monitor's work area (Spec §9). The outer window size is derived
   with AdjustWindowRectEx, so client_width/client_height are client pixels. */
void ui_theme_center_on_cursor_monitor(HWND hwnd, int client_width, int client_height);

/* The InputBox-style local modal loop (Spec §9): IsDialogMessage for keyboard
   navigation, WM_QUIT re-posted to the outer loop, returns once hwnd has been
   destroyed. The window itself handles Esc (DestroyWindow), exactly like
   InputBox. */
void ui_theme_run_modal_loop(HWND hwnd);

/* Copy NUL-terminated text to the clipboard as CF_UNICODETEXT. Returns false
   when the text is NULL, the clipboard cannot be opened or filled. */
bool ui_theme_copy_text(const wchar_t *text);
