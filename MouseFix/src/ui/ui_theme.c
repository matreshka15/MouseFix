#include "ui_theme.h"

#include <dwmapi.h>
#include <string.h>
#include <wchar.h>

#include "ui_geometry.h"

/* Spec §8: secondary text #5F5F5F, tertiary text #787878. */
#define UI_TEXT_SECONDARY_COLOR RGB(95, 95, 95)
#define UI_TEXT_TERTIARY_COLOR RGB(120, 120, 120)

/* The default height the InputBox font was built with (lfMessageFont at
   96 DPI); callers that do not care about a role pass this. */
#define UI_FONT_DEFAULT_PX 12

/* Load the message font for dpi. Returns false when even the non-DPI query
   fails (practically never); the caller then lets GDI pick a default face. */
static bool load_message_font(LOGFONTW *font, UINT dpi)
{
    NONCLIENTMETRICSW metrics;
    ZeroMemory(&metrics, sizeof(metrics));
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                                   &metrics, 0, dpi))
    {
        *font = metrics.lfMessageFont;
        return true;
    }

    ZeroMemory(&metrics, sizeof(metrics));
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                              &metrics, 0))
    {
        *font = metrics.lfMessageFont;
        return true;
    }

    ZeroMemory(font, sizeof(*font));
    return false;
}

HFONT ui_theme_create_font(UINT dpi, int px_at_96, int weight)
{
    if (dpi == 0)
        dpi = 96;
    if (px_at_96 <= 0)
        px_at_96 = UI_FONT_DEFAULT_PX;

    LOGFONTW message_font;
    if (!load_message_font(&message_font, dpi))
        message_font.lfCharSet = DEFAULT_CHARSET;

    /* Build the face by name so only the face and the style flags of the
       system font carry over: the height and weight are ours. An empty face
       name reaches GDI's font mapper, which is the acceptable last resort. */
    return CreateFontW(-MulDiv(px_at_96, (int)dpi, 96), 0, 0, 0, weight,
                       message_font.lfItalic, message_font.lfUnderline,
                       message_font.lfStrikeOut, message_font.lfCharSet,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       message_font.lfPitchAndFamily, message_font.lfFaceName);
}

int ui_theme_measure_text(HFONT font, const wchar_t *text)
{
    if (!text)
        return 0;
    int length = lstrlenW(text);
    if (length <= 0)
        return 0;

    HDC hdc = GetDC(NULL);
    if (!hdc)
        return 0;

    HGDIOBJ old_font = NULL;
    if (font)
    {
        old_font = SelectObject(hdc, font);
        if (old_font == NULL || old_font == HGDI_ERROR)
            old_font = NULL;
    }

    /* MM_TEXT logical units are pixels, so the extent does not depend on the
       DC's DPI: the font height already carries the caller's scaling. */
    SIZE size;
    int width = 0;
    if (GetTextExtentPoint32W(hdc, text, length, &size))
        width = size.cx;

    if (old_font)
        SelectObject(hdc, old_font);
    ReleaseDC(NULL, hdc);
    return width;
}

void ui_theme_apply_text(HDC hdc, UiTextRole role)
{
    if (!hdc)
        return;

    SetBkMode(hdc, TRANSPARENT);
    switch (role)
    {
    case UI_TEXT_SECONDARY:
        SetTextColor(hdc, UI_TEXT_SECONDARY_COLOR);
        break;
    case UI_TEXT_TERTIARY:
        SetTextColor(hdc, UI_TEXT_TERTIARY_COLOR);
        break;
    case UI_TEXT_PRIMARY:
    default:
        SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
        break;
    }
}

HBRUSH ui_theme_background_brush(void)
{
    return GetSysColorBrush(COLOR_WINDOW);
}

BOOL ui_theme_enable_rounded_corners(HWND hwnd)
{
    if (!hwnd)
        return FALSE;

    DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_ROUND;
    return SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE,
                                           &preference, sizeof(preference)));
}

void ui_theme_center_on_cursor_monitor(HWND hwnd, int client_width, int client_height)
{
    if (!hwnd || client_width <= 0 || client_height <= 0)
        return;

    POINT cursor = {0, 0};
    GetCursorPos(&cursor);

    RECT work_area;
    MONITORINFO info;
    info.cbSize = sizeof(info);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(monitor, &info))
    {
        work_area = info.rcWork;
    }
    else
    {
        work_area.left = 0;
        work_area.top = 0;
        work_area.right = GetSystemMetrics(SM_CXSCREEN);
        work_area.bottom = GetSystemMetrics(SM_CYSCREEN);
    }

    RECT frame = {0, 0, client_width, client_height};
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    DWORD ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!AdjustWindowRectEx(&frame, style, FALSE, ex_style))
    {
        frame.left = 0;
        frame.top = 0;
        frame.right = client_width;
        frame.bottom = client_height;
    }

    POINT target = ui_center_in_workarea(&work_area, frame.right - frame.left,
                                         frame.bottom - frame.top);
    SetWindowPos(hwnd, NULL, target.x, target.y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void ui_theme_run_modal_loop(HWND hwnd)
{
    if (!hwnd)
        return;

    MSG msg;
    while (IsWindow(hwnd))
    {
        BOOL got = GetMessage(&msg, NULL, 0, 0);
        if (got == 0)
        {
            /* WM_QUIT arrived while the window was open (e.g. the user picked
               Exit from the tray). Re-post it so the outer loop also sees it
               and the app exits instead of hanging. */
            PostQuitMessage((int)msg.wParam);
            break;
        }
        if (got == -1)
            break;

        if (!IsDialogMessage(hwnd, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
}

bool ui_theme_copy_text(const wchar_t *text)
{
    if (!text)
        return false;

    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    if (!OpenClipboard(NULL))
        return false;

    bool copied = false;
    if (EmptyClipboard())
    {
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (memory)
        {
            void *destination = GlobalLock(memory);
            if (destination)
            {
                memcpy(destination, text, bytes);
                GlobalUnlock(memory);
                if (SetClipboardData(CF_UNICODETEXT, memory) != NULL)
                {
                    copied = true;
                    memory = NULL; /* the clipboard owns the block now */
                }
            }
            if (memory)
                GlobalFree(memory);
        }
    }
    CloseClipboard();
    return copied;
}
