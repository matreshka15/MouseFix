#include "about_window.h"

#include "ui_geometry.h"
#include "ui_theme.h"
#include "../../resource.h"
#include "../utils/localization.h"

#include <commctrl.h>

#pragma comment(lib, "comctl32.lib")

/* Spec §4.1/§8 values that are not part of the shared layout helper. */
#define ABOUT_WINDOW_CLASS_NAME L"MouseFixAboutWindowClass"
#define ABOUT_SEPARATOR_COLOR RGB(228, 228, 231)
#define ABOUT_TRIAL_COLOR RGB(138, 83, 0)
#define ABOUT_BUTTON_EXTRA_WIDTH 28
#define ABOUT_BUTTON_MIN_WIDTH 75

/* Control ids. The buttons are not IDOK/IDCANCEL: only ✕ and Esc close the
   window, so there is deliberately no Cancel button to give IDCANCEL to. */
#define ID_ABOUT_ICON 2000
#define ID_ABOUT_COPY 2001
#define ID_ABOUT_EMAIL_FEEDBACK 2002
#define ID_ABOUT_STORE 2003

typedef struct
{
	const AboutWindowInfo *info;
	AboutAction action;
	UINT dpi;

	HFONT name_font;
	HFONT version_font;
	HFONT trial_font;
	HFONT copyright_font;
	HFONT button_font;

	HICON icon;
	HWND hwnd;
	HWND h_icon;
	HWND h_name;
	HWND h_version;
	HWND h_trial;
	HWND h_copyright;
	HWND buttons[3];

	AboutLayout layout;
} AboutWindowState;

/* Spec §8: high contrast must use the system text color everywhere instead of
   the fixed secondary/tertiary grays. */
static bool about_high_contrast(void)
{
	HIGHCONTRASTW contrast;
	ZeroMemory(&contrast, sizeof(contrast));
	contrast.cbSize = sizeof(contrast);
	if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0))
		return false;
	return (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

static int about_scale(const AboutWindowState *state)
{
	return (int)(state->dpi ? state->dpi : 96);
}

/* D5: the store button is only created for the trial/expired license states,
   so full/unknown users have a two-button footer and no store entry point. */
static bool about_show_store(const AboutWindowState *state)
{
	return state->info && state->info->show_store;
}

/* 11.5px and 10.5px from Spec §8 have no exact integer pixel height to pass to
   ui_theme_create_font; they round to 12 and 11. */
static void about_create_fonts(AboutWindowState *state)
{
	state->name_font = ui_theme_create_font(state->dpi, 17, FW_SEMIBOLD);
	state->version_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
	state->trial_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
	state->copyright_font = ui_theme_create_font(state->dpi, 11, FW_NORMAL);
	state->button_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
}

static void about_destroy_fonts(AboutWindowState *state)
{
	HFONT fonts[] = {
		state->name_font,
		state->version_font,
		state->trial_font,
		state->copyright_font,
		state->button_font,
	};
	for (int i = 0; i < (int)ARRAYSIZE(fonts); i++)
	{
		if (fonts[i])
			DeleteObject(fonts[i]);
	}
	state->name_font = NULL;
	state->version_font = NULL;
	state->trial_font = NULL;
	state->copyright_font = NULL;
	state->button_font = NULL;
}

static void about_set_font(HWND control, HFONT font)
{
	if (control && font)
		SendMessageW(control, WM_SETFONT, (WPARAM)font, TRUE);
}

static void about_apply_fonts(AboutWindowState *state)
{
	about_set_font(state->h_name, state->name_font);
	about_set_font(state->h_version, state->version_font);
	about_set_font(state->h_trial, state->trial_font);
	about_set_font(state->h_copyright, state->copyright_font);
	for (int i = 0; i < (int)ARRAYSIZE(state->buttons); i++)
		about_set_font(state->buttons[i], state->button_font);
}

static HICON about_load_icon(UINT dpi)
{
	HINSTANCE instance = GetModuleHandleW(NULL);
	int size = MulDiv(32, (int)(dpi ? dpi : 96), 96);
	HICON icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(IDI_MAINICON), IMAGE_ICON,
								   size, size, LR_DEFAULTCOLOR);
	if (!icon)
		icon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_MAINICON));
	return icon;
}

/* Reload the 32x32 icon after a DPI change. A failed load keeps the old icon. */
static void about_reload_icon(AboutWindowState *state)
{
	HICON icon = about_load_icon(state->dpi);
	if (!icon)
		return;
	if (state->h_icon)
		SendMessageW(state->h_icon, STM_SETICON, (WPARAM)icon, 0);
	if (state->icon)
		DestroyIcon(state->icon);
	state->icon = icon;
}

/* Buttons are standard BUTTON controls, but their own window procedure does
   not translate Esc: forward it to the parent as IDCANCEL so a focused button
   cannot swallow the close key. */
static LRESULT CALLBACK AboutButtonSubclassProc(HWND hwnd, UINT message, WPARAM wParam,
												LPARAM lParam, UINT_PTR subclass_id,
												DWORD_PTR ref_data)
{
	(void)subclass_id;
	(void)ref_data;
	if (message == WM_KEYDOWN && wParam == VK_ESCAPE)
	{
		PostMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
		return 0;
	}
	return DefSubclassProc(hwnd, message, wParam, lParam);
}

static bool about_create_children(AboutWindowState *state, HINSTANCE instance)
{
	HWND hwnd = state->hwnd;
	const wchar_t *version = (state->info && state->info->version_line) ? state->info->version_line : L"";
	const wchar_t *trial = (state->info && state->info->trial_line) ? state->info->trial_line : NULL;

	/* Icon and the left-hand STATICs first, then the right-hand buttons, so the
	   button row is created last and cannot be hidden by a wide left STATIC. */
	state->h_icon = CreateWindowExW(0, L"STATIC", L"",
									WS_CHILD | WS_VISIBLE | SS_ICON,
									0, 0, 0, 0, hwnd, (HMENU)ID_ABOUT_ICON, instance, NULL);
	state->icon = about_load_icon(state->dpi);
	if (state->h_icon && state->icon)
		SendMessageW(state->h_icon, STM_SETICON, (WPARAM)state->icon, 0);

	state->h_name = CreateWindowExW(0, L"STATIC", L"MouseFix",
									WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
									0, 0, 0, 0, hwnd, NULL, instance, NULL);
	state->h_version = CreateWindowExW(0, L"STATIC", version,
									   WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
									   0, 0, 0, 0, hwnd, NULL, instance, NULL);
	if (trial)
	{
		state->h_trial = CreateWindowExW(0, L"STATIC", trial,
										 WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
										 0, 0, 0, 0, hwnd, NULL, instance, NULL);
	}
	state->h_copyright = CreateWindowExW(0, L"STATIC", loc_str(LOC_ABOUT_COPYRIGHT),
										 WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
										 0, 0, 0, 0, hwnd, NULL, instance, NULL);

	state->buttons[0] = CreateWindowExW(0, L"BUTTON", loc_str(LOC_ABOUT_COPY_DIAG),
										WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
										0, 0, 0, 0, hwnd, (HMENU)ID_ABOUT_COPY, instance, NULL);
	state->buttons[1] = CreateWindowExW(0, L"BUTTON", loc_str(LOC_ABOUT_EMAIL_FEEDBACK),
										WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
										0, 0, 0, 0, hwnd, (HMENU)ID_ABOUT_EMAIL_FEEDBACK, instance, NULL);
	/* Tab order is copy -> issues -> store. The store button exists only for
	   AboutWindowInfo.show_store (trial/expired), so a full/unknown license has
	   a two-button row and can never return ABOUT_ACTION_OPEN_STORE; buttons[2]
	   stays NULL, which leaves an empty layout rect and about_move_control
	   skips. */
	if (about_show_store(state))
	{
		state->buttons[2] = CreateWindowExW(0, L"BUTTON", loc_str(LOC_ABOUT_OPEN_STORE),
											WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
											0, 0, 0, 0, hwnd, (HMENU)ID_ABOUT_STORE, instance, NULL);
	}
	for (int i = 0; i < (int)ARRAYSIZE(state->buttons); i++)
	{
		if (state->buttons[i])
			SetWindowSubclass(state->buttons[i], AboutButtonSubclassProc, 1, 0);
	}

	return state->h_icon && state->h_name && state->h_version && state->h_copyright &&
		   state->buttons[0] && state->buttons[1] &&
		   (!about_show_store(state) || state->buttons[2]) &&
		   (!trial || state->h_trial);
}

static int about_button_width(const AboutWindowState *state, const wchar_t *text)
{
	int scale = about_scale(state);
	int width = ui_theme_measure_text(state->button_font, text) + MulDiv(ABOUT_BUTTON_EXTRA_WIDTH, scale, 96);
	int minimum = MulDiv(ABOUT_BUTTON_MIN_WIDTH, scale, 96);
	return width < minimum ? minimum : width;
}

static void about_move_control(HWND control, const RECT *rect)
{
	if (!control || !rect)
		return;
	SetWindowPos(control, NULL, rect->left, rect->top,
				 rect->right - rect->left, rect->bottom - rect->top,
				 SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Resize the window to the layout's client size (keeping its position) and
   place every child. The copyright sits on its own row below the buttons, and
   the measured-width clamp keeps the wide Spec §4.1 rect from spanning the
   whole client row (only the label's pixels invalidate on repaint). */
static void about_layout_controls(AboutWindowState *state, HWND hwnd)
{
	int scale = about_scale(state);
	bool trial = state->info && state->info->trial_line;
	int button_count = about_show_store(state) ? 3 : 2;
	int widths[3];

	/* Passed in the layout's left-to-right order: copy, issues, store. Only
	   the buttons that exist are measured; button_count tells the layout
	   helper whether the rightmost button is store or issues. */
	widths[0] = about_button_width(state, loc_str(LOC_ABOUT_COPY_DIAG));
	widths[1] = about_button_width(state, loc_str(LOC_ABOUT_EMAIL_FEEDBACK));
	if (button_count == 3)
		widths[2] = about_button_width(state, loc_str(LOC_ABOUT_OPEN_STORE));
	else
		widths[2] = 0;

	state->layout = ui_make_about_layout(state->dpi, trial, widths, button_count);

	about_move_control(state->h_icon, &state->layout.icon);
	about_move_control(state->h_name, &state->layout.name);
	about_move_control(state->h_version, &state->layout.version);
	about_move_control(state->h_trial, &state->layout.trial);

	RECT copyright = state->layout.copyright;
	int copyright_width = ui_theme_measure_text(state->copyright_font, loc_str(LOC_ABOUT_COPYRIGHT));
	if (copyright_width > 0 && copyright.left + copyright_width < copyright.right)
		copyright.right = copyright.left + copyright_width + scale;
	about_move_control(state->h_copyright, &copyright);
	state->layout.copyright = copyright;

	for (int i = 0; i < (int)ARRAYSIZE(state->buttons); i++)
		about_move_control(state->buttons[i], &state->layout.buttons[i]);

	RECT frame = {0, 0, state->layout.window.right, state->layout.window.bottom};
	DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
	DWORD ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	if (!AdjustWindowRectEx(&frame, style, FALSE, ex_style))
	{
		SetRect(&frame, 0, 0, state->layout.window.right, state->layout.window.bottom);
	}
	SetWindowPos(hwnd, NULL, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
				 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK AboutWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	AboutWindowState *state = (AboutWindowState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

	switch (message)
	{
	case WM_COMMAND:
		if (!state)
			break;
		switch (LOWORD(wParam))
		{
		case ID_ABOUT_COPY:
			state->action = ABOUT_ACTION_COPY_DIAGNOSTICS;
			DestroyWindow(hwnd);
			return 0;
		case ID_ABOUT_EMAIL_FEEDBACK:
			state->action = ABOUT_ACTION_EMAIL_FEEDBACK;
			DestroyWindow(hwnd);
			return 0;
		case ID_ABOUT_STORE:
			/* The control only exists when show_store created it, so this action
			   can never be returned without the store button. */
			if (about_show_store(state))
			{
				state->action = ABOUT_ACTION_OPEN_STORE;
				DestroyWindow(hwnd);
			}
			return 0;
		case IDCANCEL:
			/* IsDialogMessage translates Esc here for a focused child; the
			   window and button paths below cover the other focus cases. */
			DestroyWindow(hwnd);
			return 0;
		default:
			break;
		}
		break;

	case WM_KEYDOWN:
		if (wParam == VK_ESCAPE)
		{
			DestroyWindow(hwnd);
			return 0;
		}
		break;

	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;

	case WM_DPICHANGED:
		if (state)
		{
			RECT suggested = *(const RECT *)lParam;
			UINT dpi = HIWORD(wParam);
			if (dpi != 0)
				state->dpi = dpi;
			about_destroy_fonts(state);
			about_create_fonts(state);
			about_apply_fonts(state);
			about_reload_icon(state);
			about_layout_controls(state, hwnd);
			SetWindowPos(hwnd, NULL, suggested.left, suggested.top, 0, 0,
						 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		}
		return 0;

	case WM_CTLCOLORSTATIC:
		{
			HDC hdc = (HDC)wParam;
			HWND control = (HWND)lParam;
			if (hdc)
			{
				SetBkMode(hdc, TRANSPARENT);
				if (!state || about_high_contrast())
				{
					SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
				}
				else if (control == state->h_trial)
				{
					SetTextColor(hdc, ABOUT_TRIAL_COLOR);
				}
				else if (control == state->h_copyright)
				{
					ui_theme_apply_text(hdc, UI_TEXT_TERTIARY);
				}
				else if (control == state->h_version)
				{
					ui_theme_apply_text(hdc, UI_TEXT_SECONDARY);
				}
				else
				{
					ui_theme_apply_text(hdc, UI_TEXT_PRIMARY);
				}
			}
			return (LRESULT)ui_theme_background_brush();
		}

	case WM_ERASEBKGND:
		/* WM_PAINT repaints the whole client area with the theme background. */
		return 1;

	case WM_PAINT:
		{
			PAINTSTRUCT paint;
			HDC hdc = BeginPaint(hwnd, &paint);
			RECT client;
			GetClientRect(hwnd, &client);
			FillRect(hdc, &client, ui_theme_background_brush());
			if (state && !IsRectEmpty(&state->layout.footer_separator))
			{
				COLORREF color = about_high_contrast() ? GetSysColor(COLOR_WINDOWTEXT)
													   : ABOUT_SEPARATOR_COLOR;
				HBRUSH separator = CreateSolidBrush(color);
				if (separator)
				{
					FillRect(hdc, &state->layout.footer_separator, separator);
					DeleteObject(separator);
				}
			}
			EndPaint(hwnd, &paint);
		}
		return 0;

	default:
		break;
	}

	return DefWindowProcW(hwnd, message, wParam, lParam);
}

AboutAction about_window_show(HWND owner, const AboutWindowInfo *info)
{
	static const AboutWindowInfo empty_info = {NULL, NULL, false};
	HINSTANCE instance = GetModuleHandleW(NULL);
	WNDCLASSEXW wc;
	HWND hwnd;
	AboutWindowState state;

	if (!info)
		info = &empty_info;

	ZeroMemory(&wc, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = AboutWindowProc;
	wc.hInstance = instance;
	wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_MAINICON));
	wc.hIconSm = wc.hIcon;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.hbrBackground = ui_theme_background_brush();
	wc.lpszClassName = ABOUT_WINDOW_CLASS_NAME;
	if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
		return ABOUT_ACTION_NONE;

	hwnd = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_TOOLWINDOW, ABOUT_WINDOW_CLASS_NAME,
						   loc_str(LOC_ABOUT_WINDOW_TITLE),
						   WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
						   CW_USEDEFAULT, CW_USEDEFAULT, 320, 200,
						   owner, NULL, instance, NULL);
	if (!hwnd)
		return ABOUT_ACTION_NONE;

	ZeroMemory(&state, sizeof(state));
	state.hwnd = hwnd;
	state.info = info;
	state.action = ABOUT_ACTION_NONE;
	/* The window is created hidden; its monitor decides the DPI from here on. */
	state.dpi = GetDpiForWindow(hwnd);
	if (state.dpi == 0)
		state.dpi = GetDpiForSystem();
	if (state.dpi == 0)
		state.dpi = 96;
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&state);

	about_create_fonts(&state);
	if (!about_create_children(&state, instance))
	{
		DestroyWindow(hwnd);
		about_destroy_fonts(&state);
		if (state.icon)
			DestroyIcon(state.icon);
		return ABOUT_ACTION_NONE;
	}

	about_apply_fonts(&state);
	about_layout_controls(&state, hwnd);
	ui_theme_center_on_cursor_monitor(hwnd, state.layout.window.right, state.layout.window.bottom);
	ui_theme_enable_rounded_corners(hwnd);

	ShowWindow(hwnd, SW_SHOW);
	SetForegroundWindow(hwnd);
	SetFocus(state.buttons[0]);

	ui_theme_run_modal_loop(hwnd);

	/* The main window can be destroyed from inside this loop (session end or
	   Exit from the tray); the owned window may already be gone. */
	if (IsWindow(hwnd))
		DestroyWindow(hwnd);
	about_destroy_fonts(&state);
	if (state.icon)
		DestroyIcon(state.icon);

	return state.action;
}

bool about_window_focus_existing(void)
{
	HWND hwnd = FindWindowW(ABOUT_WINDOW_CLASS_NAME, NULL);

	if (!hwnd)
		return false;
	if (IsIconic(hwnd))
		ShowWindow(hwnd, SW_RESTORE);
	SetForegroundWindow(hwnd);
	return true;
}
