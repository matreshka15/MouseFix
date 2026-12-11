#include "stats_window.h"

#include "ui_format.h"
#include "ui_geometry.h"
#include "ui_theme.h"
#include "../../resource.h"
#include "../utils/localization.h"

#include <commctrl.h>
#include <strsafe.h>

#pragma comment(lib, "comctl32.lib")

/* Spec 5.1/8 values that are not part of the shared layout helper. The
   fractional font sizes (24, 20, 12.5, 11.5, 10.5) are rounded to whole pixel
   heights for CreateFontW, matching the About window's approach. */
#define STATS_WINDOW_CLASS_NAME L"MouseFixStatsWindowClass"
#define STATS_SEPARATOR_COLOR RGB(228, 228, 231)
#define STATS_BUTTON_EXTRA_WIDTH 28
#define STATS_COUNT_BUFFER_SIZE 64
#define STATS_KEYS_BUFFER_SIZE 256
#define STATS_TEXT_BUFFER_SIZE 128

/* Private same-thread message: the tray Reset command asks an already-open
   window to render a fresh snapshot in place (Spec §5 D7). WM_APP+1 is outside
   the WM_USER ids menu_ids.h assigns. */
#define STATS_REFRESH_MESSAGE (WM_APP + 1)

/* Control ids. The reset button is not IDOK/IDCANCEL: only the title-bar close
   button and Esc close the window. */
#define ID_STATS_RESET 3000

#define STATS_BLOCK_TYPE_COUNT ((int)DEBOUNCE_BLOCK_TYPE_COUNT)

typedef struct
{
    StatsSnapshot current;
    StatsResetFn on_reset;
    void *ctx;
    UINT dpi;
    bool empty;
    int key_lines;

    HFONT session_label_font;   /* 11px secondary label */
    HFONT session_value_font;   /* 24px semibold main number */
    HFONT empty_value_font;     /* 20px semibold empty-state number */
    HFONT cumulative_font;      /* 11.5px secondary */
    HFONT why_font;             /* 10.5px semibold section label */
    HFONT type_name_font;       /* 12.5px semibold row title */
    HFONT type_desc_font;       /* 10.5px secondary description */
    HFONT type_count_font;      /* 12px row count */
    HFONT type_percent_font;    /* 10.5px tertiary percentage */
    HFONT keys_label_font;      /* 10.5px semibold section label */
    HFONT keys_text_font;       /* 11px body */
    HFONT reset_note_font;      /* 10px tertiary note */
    HFONT empty_font;           /* 11.5px secondary empty notice */
    HFONT button_font;          /* standard BUTTON control */

    HWND hwnd;
    HWND h_session_label;
    HWND h_session_value;
    HWND h_cumulative;
    HWND h_empty;
    HWND h_why_label;
    HWND h_type_label[DEBOUNCE_BLOCK_TYPE_COUNT];
    HWND h_type_desc[DEBOUNCE_BLOCK_TYPE_COUNT];
    HWND h_type_count[DEBOUNCE_BLOCK_TYPE_COUNT];
    HWND h_type_percent[DEBOUNCE_BLOCK_TYPE_COUNT];
    HWND h_keys_label;
    HWND h_keys_text;
    HWND h_reset_note;
    HWND h_reset_button;

    StatsLayout layout;
} StatsWindowState;

/* Spec 8: high contrast must use the system text color everywhere instead of
   the fixed secondary/tertiary grays, and a single highlight color for the
   composition bar. */
static bool stats_high_contrast(void)
{
    HIGHCONTRASTW contrast;
    ZeroMemory(&contrast, sizeof(contrast));
    contrast.cbSize = sizeof(contrast);
    if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0))
        return false;
    return (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

static int stats_scale(const StatsWindowState *state)
{
    return (int)(state->dpi ? state->dpi : 96);
}

static void stats_create_fonts(StatsWindowState *state)
{
    state->session_label_font = ui_theme_create_font(state->dpi, 11, FW_NORMAL);
    state->session_value_font = ui_theme_create_font(state->dpi, 24, FW_SEMIBOLD);
    state->empty_value_font = ui_theme_create_font(state->dpi, 20, FW_SEMIBOLD);
    state->cumulative_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
    state->why_font = ui_theme_create_font(state->dpi, 11, FW_SEMIBOLD);
    state->type_name_font = ui_theme_create_font(state->dpi, 13, FW_SEMIBOLD);
    state->type_desc_font = ui_theme_create_font(state->dpi, 11, FW_NORMAL);
    state->type_count_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
    state->type_percent_font = ui_theme_create_font(state->dpi, 11, FW_NORMAL);
    state->keys_label_font = ui_theme_create_font(state->dpi, 11, FW_SEMIBOLD);
    state->keys_text_font = ui_theme_create_font(state->dpi, 11, FW_NORMAL);
    state->reset_note_font = ui_theme_create_font(state->dpi, 10, FW_NORMAL);
    state->empty_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
    state->button_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
}

static void stats_destroy_fonts(StatsWindowState *state)
{
    HFONT fonts[] = {
        state->session_label_font,
        state->session_value_font,
        state->empty_value_font,
        state->cumulative_font,
        state->why_font,
        state->type_name_font,
        state->type_desc_font,
        state->type_count_font,
        state->type_percent_font,
        state->keys_label_font,
        state->keys_text_font,
        state->reset_note_font,
        state->empty_font,
        state->button_font,
    };
    for (int i = 0; i < (int)ARRAYSIZE(fonts); i++)
    {
        if (fonts[i])
            DeleteObject(fonts[i]);
    }
    state->session_label_font = NULL;
    state->session_value_font = NULL;
    state->empty_value_font = NULL;
    state->cumulative_font = NULL;
    state->why_font = NULL;
    state->type_name_font = NULL;
    state->type_desc_font = NULL;
    state->type_count_font = NULL;
    state->type_percent_font = NULL;
    state->keys_label_font = NULL;
    state->keys_text_font = NULL;
    state->reset_note_font = NULL;
    state->empty_font = NULL;
    state->button_font = NULL;
}

static void stats_set_font(HWND control, HFONT font)
{
    if (control && font)
        SendMessageW(control, WM_SETFONT, (WPARAM)font, TRUE);
}

static void stats_apply_fonts(StatsWindowState *state)
{
    HFONT value_font = state->empty ? state->empty_value_font : state->session_value_font;
    stats_set_font(state->h_session_label, state->session_label_font);
    stats_set_font(state->h_session_value, value_font);
    stats_set_font(state->h_cumulative, state->cumulative_font);
    stats_set_font(state->h_empty, state->empty_font);
    stats_set_font(state->h_why_label, state->why_font);
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        stats_set_font(state->h_type_label[i], state->type_name_font);
        stats_set_font(state->h_type_desc[i], state->type_desc_font);
        stats_set_font(state->h_type_count[i], state->type_count_font);
        stats_set_font(state->h_type_percent[i], state->type_percent_font);
    }
    stats_set_font(state->h_keys_label, state->keys_label_font);
    stats_set_font(state->h_keys_text, state->keys_text_font);
    stats_set_font(state->h_reset_note, state->reset_note_font);
    stats_set_font(state->h_reset_button, state->button_font);
}

static void stats_move_control(HWND control, const RECT *rect)
{
    if (!control || !rect)
        return;
    SetWindowPos(control, NULL, rect->left, rect->top,
                 rect->right - rect->left, rect->bottom - rect->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

static void stats_show_control(HWND control, bool visible)
{
    if (control)
        ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
}

/* The reset button width is measured, not derived from the spec's 96 DPI
   number, so the English "Reset session stats" fits at every DPI. */
static int stats_reset_button_width(const StatsWindowState *state)
{
    int width = ui_theme_measure_text(state->button_font, loc_str(LOC_STATS_RESET));
    if (width <= 0)
        return 0;
    return width + MulDiv(STATS_BUTTON_EXTRA_WIDTH, stats_scale(state), 96);
}

/* Width of the key-source line at the current DPI: the layout gives it
   W - 48 at 96 DPI (Spec 5.1). */
static int stats_keys_text_width(UINT dpi)
{
    return MulDiv(470 - 48, (int)(dpi ? dpi : 96), 96);
}

/* Spec 9: measure the key-source line with DT_CALCRECT|DT_WORDBREAK at the
   key-source width and pass the resulting line count (1 or 2) to the layout.
   The single-line extent supplies the per-line height for the division. */
static int stats_measure_key_lines(StatsWindowState *state, const wchar_t *text)
{
    int line_height;
    int total_height;
    int lines;
    HDC hdc;
    HGDIOBJ previous;

    if (!text || !text[0])
        return 1;

    hdc = GetDC(state->hwnd);
    if (!hdc)
        return 1;

    previous = NULL;
    if (state->keys_text_font)
    {
        previous = SelectObject(hdc, state->keys_text_font);
        if (previous == HGDI_ERROR)
            previous = NULL;
    }

    RECT wrapped = {0, 0, stats_keys_text_width(state->dpi), 0};
    DrawTextW(hdc, text, -1, &wrapped, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    RECT single = {0, 0, 0, 0};
    DrawTextW(hdc, text, -1, &single, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);

    if (previous)
        SelectObject(hdc, previous);
    ReleaseDC(state->hwnd, hdc);

    line_height = (int)(single.bottom - single.top);
    total_height = (int)(wrapped.bottom - wrapped.top);
    if (line_height <= 0)
        return 1;
    lines = (total_height + line_height / 2) / line_height;
    if (lines < 1)
        lines = 1;
    if (lines > 2)
        lines = 2;
    return lines;
}

/* Move every child to its layout rect, resize the window to the layout's
   client size (keeping its position), and show/hide the parts of the compact
   empty state. The window module derives the outer size with
   AdjustWindowRectEx (Spec 9). */
static void stats_layout_controls(StatsWindowState *state, HWND hwnd)
{
    int scale = stats_scale(state);
    int width = MulDiv(470, scale, 96);
    wchar_t keys[STATS_KEYS_BUFFER_SIZE];
    RECT empty_rect;
    RECT frame;
    DWORD style;
    DWORD ex_style;

    if (!ui_format_button_source(keys, ARRAYSIZE(keys), state->current.button_counts, NULL))
        keys[0] = L'\0';
    state->key_lines = state->empty ? 1 : stats_measure_key_lines(state, keys);
    state->layout = ui_make_stats_layout(state->dpi, state->empty, state->key_lines,
                                         stats_reset_button_width(state));

    stats_move_control(state->h_session_label, &state->layout.session_label);
    stats_move_control(state->h_session_value, &state->layout.session_value);
    stats_move_control(state->h_cumulative, &state->layout.cumulative);

    /* The compact empty state's notice has no rect field in StatsLayout
       (Spec 5.1 puts it at client 24, 112); derive it here. */
    SetRect(&empty_rect, MulDiv(24, scale, 96), MulDiv(112, scale, 96),
            width - MulDiv(24, scale, 96), MulDiv(112, scale, 96) + MulDiv(18, scale, 96));
    stats_move_control(state->h_empty, &empty_rect);

    stats_move_control(state->h_why_label, &state->layout.why_label);
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        stats_move_control(state->h_type_label[i], &state->layout.type_label[i]);
        stats_move_control(state->h_type_desc[i], &state->layout.type_desc[i]);
        stats_move_control(state->h_type_count[i], &state->layout.type_count[i]);
        stats_move_control(state->h_type_percent[i], &state->layout.type_percent[i]);
    }
    stats_move_control(state->h_keys_label, &state->layout.keys_label);
    stats_move_control(state->h_keys_text, &state->layout.keys_text);
    stats_move_control(state->h_reset_note, &state->layout.reset_note);
    stats_move_control(state->h_reset_button, &state->layout.reset_button);

    SetRect(&frame, 0, 0, state->layout.window.right, state->layout.window.bottom);
    style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!AdjustWindowRectEx(&frame, style, FALSE, ex_style))
        SetRect(&frame, 0, 0, state->layout.window.right, state->layout.window.bottom);
    SetWindowPos(hwnd, NULL, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Digits only: the label controls carry all wording, so a count never gets a
   hard-coded unit or noun (Spec 11). */
static void stats_set_count_text(HWND control, uint64_t value)
{
    wchar_t text[STATS_COUNT_BUFFER_SIZE];
    if (!control)
        return;
    if (!ui_format_count(text, ARRAYSIZE(text), value, NULL))
        text[0] = L'\0';
    SetWindowTextW(control, text);
}

static void stats_set_text(HWND control, const wchar_t *text)
{
    if (control)
        SetWindowTextW(control, text ? text : L"");
}

static void stats_refresh_texts(StatsWindowState *state)
{
    wchar_t count[STATS_COUNT_BUFFER_SIZE];
    wchar_t text[STATS_TEXT_BUFFER_SIZE];
    wchar_t keys[STATS_KEYS_BUFFER_SIZE];
    uint32_t shares[DEBOUNCE_BLOCK_TYPE_COUNT];
    const StatsSnapshot *snapshot = &state->current;

    stats_set_count_text(state->h_session_value, snapshot->session_total);
    ui_format_count(count, ARRAYSIZE(count), snapshot->cumulative_total, NULL);
    StringCchPrintfW(text, ARRAYSIZE(text), loc_str(LOC_STATS_CUMULATIVE_FMT), count);
    stats_set_text(state->h_cumulative, text);

    ui_compute_shares(snapshot->type_counts, STATS_BLOCK_TYPE_COUNT, shares);
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        stats_set_count_text(state->h_type_count[i], snapshot->type_counts[i]);
        ui_format_percent(count, ARRAYSIZE(count), shares[i], NULL);
        stats_set_text(state->h_type_percent[i], count);
    }

    if (ui_format_button_source(keys, ARRAYSIZE(keys), snapshot->button_counts, NULL))
        stats_set_text(state->h_keys_text, keys);
    else
        stats_set_text(state->h_keys_text, L"");
}

/* Render the current snapshot in place: font choice for the main number,
   texts, which controls exist, and the window size. Called once at open and
   again after a reset, so the window never has to close to refresh. */
static void stats_apply_snapshot(StatsWindowState *state, HWND hwnd)
{
    bool full;

    state->empty = state->current.session_total == 0;
    full = !state->empty;

    stats_apply_fonts(state);
    stats_refresh_texts(state);
    stats_show_control(state->h_session_label, true);
    stats_show_control(state->h_session_value, true);
    stats_show_control(state->h_cumulative, true);
    stats_show_control(state->h_empty, !full);
    stats_show_control(state->h_why_label, full);
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        stats_show_control(state->h_type_label[i], full);
        stats_show_control(state->h_type_desc[i], full);
        stats_show_control(state->h_type_count[i], full);
        stats_show_control(state->h_type_percent[i], full);
    }
    stats_show_control(state->h_keys_label, full);
    stats_show_control(state->h_keys_text, full);
    /* Without a reset callback there is nothing the button could do. */
    stats_show_control(state->h_reset_note, full && state->on_reset != NULL);
    stats_show_control(state->h_reset_button, full && state->on_reset != NULL);

    stats_layout_controls(state, hwnd);
    InvalidateRect(hwnd, NULL, TRUE);
}

/* Accent-derived tints from Spec 5.1: the system accent at 100%/45%/72% over
   the window background, matching the 100/45/72 order of the three rows. */
static COLORREF stats_tint(COLORREF accent, COLORREF background, int percent)
{
    int red = GetRValue(background) + (GetRValue(accent) - GetRValue(background)) * percent / 100;
    int green = GetGValue(background) + (GetGValue(accent) - GetGValue(background)) * percent / 100;
    int blue = GetBValue(background) + (GetBValue(accent) - GetBValue(background)) * percent / 100;
    if (red < 0) red = 0; else if (red > 255) red = 255;
    if (green < 0) green = 0; else if (green > 255) green = 255;
    if (blue < 0) blue = 0; else if (blue > 255) blue = 255;
    return RGB(red, green, blue);
}

/* Segment/dot color for one block type. High contrast collapses everything to
   COLOR_HIGHLIGHT (Spec 8). */
static COLORREF stats_segment_color(int index)
{
    static const int tints[DEBOUNCE_BLOCK_TYPE_COUNT] = {100, 45, 72};
    if (stats_high_contrast())
        return GetSysColor(COLOR_HIGHLIGHT);
    if (index < 0 || index >= STATS_BLOCK_TYPE_COUNT)
        index = 0;
    return stats_tint(GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_WINDOW), tints[index]);
}

/* The composition bar: one rounded strip split by the percentage shares. Zero
   shares are skipped entirely, and the last drawn segment takes the remaining
   pixel width so rounding never leaves a gap at the right edge. */
static void stats_paint_bar(HDC hdc, const StatsWindowState *state)
{
    uint32_t shares[DEBOUNCE_BLOCK_TYPE_COUNT];
    const RECT *bar = &state->layout.bar;
    int scale = stats_scale(state);
    int radius;
    int width;
    int cursor;
    int remaining;
    int saved;
    HRGN clip;

    if (IsRectEmpty(bar))
        return;

    ui_compute_shares(state->current.type_counts, STATS_BLOCK_TYPE_COUNT, shares);

    radius = MulDiv(4, scale, 96);
    if (radius < 1)
        radius = 1;
    width = (int)(bar->right - bar->left);
    if (width <= 0)
        return;

    clip = CreateRoundRectRgn(bar->left, bar->top, bar->right + 1, bar->bottom + 1,
                              radius * 2, radius * 2);
    saved = SaveDC(hdc);
    if (clip)
        SelectClipRgn(hdc, clip);

    cursor = (int)bar->left;
    remaining = width;
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        bool last = true;
        int segment;
        HBRUSH brush;
        RECT rect;

        if (shares[i] == 0)
            continue;
        for (int j = i + 1; j < STATS_BLOCK_TYPE_COUNT; j++)
        {
            if (shares[j] != 0)
                last = false;
        }
        segment = last ? remaining : MulDiv(width, (int)shares[i], 100);
        if (segment <= 0)
            continue;
        SetRect(&rect, cursor, bar->top, cursor + segment, bar->bottom);
        brush = CreateSolidBrush(stats_segment_color(i));
        if (brush)
        {
            FillRect(hdc, &rect, brush);
            DeleteObject(brush);
        }
        cursor += segment;
        remaining -= segment;
    }

    if (saved)
        RestoreDC(hdc, saved);
    if (clip)
        DeleteObject(clip);
}

/* The 8x8 row dots share the bar's colors, so the legend and the bar read as
   one encoding. These are the only non-text pixels besides the separators. */
static void stats_paint_dots(HDC hdc, const StatsWindowState *state)
{
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        const RECT *dot = &state->layout.type_dot[i];
        HBRUSH brush;
        if (IsRectEmpty(dot))
            continue;
        brush = CreateSolidBrush(stats_segment_color(i));
        if (brush)
        {
            FillRect(hdc, dot, brush);
            DeleteObject(brush);
        }
    }
}

static void stats_paint_separator(HDC hdc, const StatsWindowState *state)
{
    COLORREF color;
    HBRUSH brush;
    if (IsRectEmpty(&state->layout.footer_separator))
        return;
    color = stats_high_contrast() ? GetSysColor(COLOR_WINDOWTEXT) : STATS_SEPARATOR_COLOR;
    brush = CreateSolidBrush(color);
    if (brush)
    {
        FillRect(hdc, &state->layout.footer_separator, brush);
        DeleteObject(brush);
    }
}

/* Text color per control. High contrast overrides every role with the system
   text color in WM_CTLCOLORSTATIC itself. */
static UiTextRole stats_text_role(const StatsWindowState *state, HWND control)
{
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        if (control == state->h_type_desc[i])
            return UI_TEXT_SECONDARY;
        if (control == state->h_type_percent[i])
            return UI_TEXT_TERTIARY;
    }
    if (control == state->h_session_label || control == state->h_cumulative ||
        control == state->h_why_label || control == state->h_keys_label ||
        control == state->h_empty)
        return UI_TEXT_SECONDARY;
    if (control == state->h_reset_note)
        return UI_TEXT_TERTIARY;
    return UI_TEXT_PRIMARY;
}

static void stats_handle_reset(StatsWindowState *state)
{
    StatsSnapshot next;

    if (!state->on_reset)
        return;
    ZeroMemory(&next, sizeof(next));
    if (!state->on_reset(state->ctx, &next))
        return;
    state->current = next;
    stats_apply_snapshot(state, state->hwnd);
    if (state->empty)
        SetFocus(state->hwnd);
    else if (state->h_reset_button)
        SetFocus(state->h_reset_button);
}

/* A standard BUTTON control does not translate Esc itself; forward it to the
   parent as IDCANCEL so a focused reset button cannot swallow the close key. */
static LRESULT CALLBACK StatsButtonSubclassProc(HWND hwnd, UINT message, WPARAM wParam,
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

static HWND stats_create_static(HWND parent, HINSTANCE instance, const wchar_t *text,
                                DWORD style)
{
    return CreateWindowExW(0, L"STATIC", text ? text : L"",
                           WS_CHILD | style | SS_NOPREFIX,
                           0, 0, 0, 0, parent, NULL, instance, NULL);
}

static bool stats_create_children(StatsWindowState *state, HINSTANCE instance)
{
    HWND hwnd = state->hwnd;
    static const LocId names[DEBOUNCE_BLOCK_TYPE_COUNT] = {
        LOC_STATS_TYPE_BOUNCE, LOC_STATS_TYPE_DRAG, LOC_STATS_TYPE_WHEEL};
    static const LocId descriptions[DEBOUNCE_BLOCK_TYPE_COUNT] = {
        LOC_STATS_TYPE_BOUNCE_DESC, LOC_STATS_TYPE_DRAG_DESC, LOC_STATS_TYPE_WHEEL_DESC};
    bool ok = true;

    /* Summary block first, then the full-state rows. Counts and percentages are
       created after the labels and descriptions whose rects they overlap, so
       they always sit on top in z-order. The button row is created last. */
    state->h_session_label = stats_create_static(hwnd, instance, loc_str(LOC_STATS_SESSION_LABEL),
                                                 SS_LEFT);
    state->h_session_value = stats_create_static(hwnd, instance, L"0", SS_LEFT);
    state->h_cumulative = stats_create_static(hwnd, instance, L"", SS_LEFT);
    state->h_empty = stats_create_static(hwnd, instance, loc_str(LOC_STATS_EMPTY), SS_LEFT);
    state->h_why_label = stats_create_static(hwnd, instance, loc_str(LOC_STATS_WHY), SS_LEFT);

    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        state->h_type_label[i] = stats_create_static(hwnd, instance, loc_str(names[i]), SS_LEFT);
        state->h_type_desc[i] = stats_create_static(hwnd, instance, loc_str(descriptions[i]),
                                                    SS_LEFT);
    }
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        state->h_type_count[i] = stats_create_static(hwnd, instance, L"0", SS_RIGHT);
        state->h_type_percent[i] = stats_create_static(hwnd, instance, L"", SS_RIGHT);
    }

    state->h_keys_label = stats_create_static(hwnd, instance, loc_str(LOC_STATS_KEYS), SS_LEFT);
    state->h_keys_text = stats_create_static(hwnd, instance, L"", SS_LEFT | SS_WORDELLIPSIS);
    state->h_reset_note = stats_create_static(hwnd, instance, loc_str(LOC_STATS_RESET_NOTE),
                                              SS_RIGHT);

    state->h_reset_button = CreateWindowExW(0, L"BUTTON", loc_str(LOC_STATS_RESET),
                                            WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                                            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)ID_STATS_RESET,
                                            instance, NULL);
    if (state->h_reset_button)
        SetWindowSubclass(state->h_reset_button, StatsButtonSubclassProc, 1, 0);

    if (!state->h_session_label || !state->h_session_value || !state->h_cumulative ||
        !state->h_empty || !state->h_why_label || !state->h_keys_label ||
        !state->h_keys_text || !state->h_reset_note || !state->h_reset_button)
        ok = false;
    for (int i = 0; i < STATS_BLOCK_TYPE_COUNT; i++)
    {
        if (!state->h_type_label[i] || !state->h_type_desc[i] ||
            !state->h_type_count[i] || !state->h_type_percent[i])
            ok = false;
    }
    return ok;
}

static LRESULT CALLBACK StatsWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    StatsWindowState *state = (StatsWindowState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (message)
    {
    case STATS_REFRESH_MESSAGE:
        /* Copy first: the snapshot pointer is only valid for this call. */
        if (state && lParam)
        {
            state->current = *(const StatsSnapshot *)lParam;
            stats_apply_snapshot(state, hwnd);
        }
        return 0;

    case WM_COMMAND:
        if (!state)
            break;
        switch (LOWORD(wParam))
        {
        case ID_STATS_RESET:
            stats_handle_reset(state);
            return 0;
        case IDCANCEL:
            /* IsDialogMessage translates Esc here for a focused child; the
               window and button paths cover the other focus cases. */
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
            stats_destroy_fonts(state);
            stats_create_fonts(state);
            stats_apply_fonts(state);
            stats_layout_controls(state, hwnd);
            SetWindowPos(hwnd, NULL, suggested.left, suggested.top, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;

    case WM_CTLCOLORSTATIC:
        {
            HDC hdc = (HDC)wParam;
            HWND control = (HWND)lParam;
            if (hdc)
            {
                SetBkMode(hdc, TRANSPARENT);
                if (!state || stats_high_contrast())
                    SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
                else
                    ui_theme_apply_text(hdc, stats_text_role(state, control));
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
            if (state)
            {
                stats_paint_separator(hdc, state);
                if (!state->empty)
                {
                    stats_paint_bar(hdc, state);
                    stats_paint_dots(hdc, state);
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

bool stats_window_show(HWND owner, const StatsSnapshot *snapshot, StatsResetFn on_reset, void *ctx)
{
    static const StatsSnapshot empty_snapshot = {0};
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    HWND hwnd;
    StatsWindowState state;

    if (!snapshot)
        snapshot = &empty_snapshot;

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = StatsWindowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_MAINICON));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = ui_theme_background_brush();
    wc.lpszClassName = STATS_WINDOW_CLASS_NAME;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    hwnd = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_TOOLWINDOW, STATS_WINDOW_CLASS_NAME,
                           loc_str(LOC_STATS_TITLE),
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                           CW_USEDEFAULT, CW_USEDEFAULT, 320, 200,
                           owner, NULL, instance, NULL);
    if (!hwnd)
        return false;

    ZeroMemory(&state, sizeof(state));
    state.hwnd = hwnd;
    state.current = *snapshot;
    state.on_reset = on_reset;
    state.ctx = ctx;
    /* The window is created hidden; its monitor decides the DPI from here on. */
    state.dpi = GetDpiForWindow(hwnd);
    if (state.dpi == 0)
        state.dpi = GetDpiForSystem();
    if (state.dpi == 0)
        state.dpi = 96;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&state);

    stats_create_fonts(&state);
    if (!stats_create_children(&state, instance))
    {
        DestroyWindow(hwnd);
        stats_destroy_fonts(&state);
        return false;
    }

    stats_apply_snapshot(&state, hwnd);
    ui_theme_center_on_cursor_monitor(hwnd, state.layout.window.right, state.layout.window.bottom);
    ui_theme_enable_rounded_corners(hwnd);

    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    if (!state.empty && state.h_reset_button)
        SetFocus(state.h_reset_button);

    ui_theme_run_modal_loop(hwnd);

    /* The main window can be destroyed from inside this loop (session end or
       Exit from the tray); the owned window may already be gone. */
    if (IsWindow(hwnd))
        DestroyWindow(hwnd);
    stats_destroy_fonts(&state);
    return true;
}

bool stats_window_focus_existing(void)
{
    HWND hwnd = FindWindowW(STATS_WINDOW_CLASS_NAME, NULL);

    if (!hwnd)
        return false;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    return true;
}

void stats_window_refresh_if_open(const StatsSnapshot *snapshot)
{
    HWND hwnd;
    DWORD process_id = 0;

    if (!snapshot)
        return;
    hwnd = FindWindowW(STATS_WINDOW_CLASS_NAME, NULL);
    if (!hwnd)
        return;
    /* FindWindowW searches the desktop, and a second MouseFix instance can be
       running with the same window class. Never hand a stack snapshot pointer
       to a window this process does not own; the same-process lookup the modal
       loop needs is unchanged. */
    GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id != GetCurrentProcessId())
        return;
    /* Same thread: the window's modal loop still dispatches this, so the new
       snapshot is rendered before the tray command returns. */
    SendMessageW(hwnd, STATS_REFRESH_MESSAGE, 0, (LPARAM)snapshot);
}
