/* Headless window-level smoke test for the 1.0.15 About and statistics windows
   (Task 4, design spec D8). The real about_window.c and stats_window.c are
   compiled in: their blocking *_window_show calls run on the main thread while
   a worker thread finds the window by class name, performs the checks and then
   posts WM_CLOSE so the local modal loop can end. No tray icon, low-level hook
   or product install is involved.

   The test uses only public headers plus the documented window class names and
   the store button's private control id. It must not depend on any of the
   windows' static helpers: the point is to exercise the real windows as they
   are assembled for the product, not a reimplementation of them.

   Determinism/safety: a real MouseFix instance may be running on the same
   desktop with the same window class names, so every top-level lookup filters
   by owning process id before the smoke touches a window. A watchdog thread
   turns a hypothetical modal-loop hang into a visible non-zero exit. */

#include <windows.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

#include "../src/ui/about_window.h"
#include "../src/ui/stats_window.h"
#include "../src/utils/localization.h"

/* Window class names from about_window.c / stats_window.c. The windows'
   *_window_focus_existing() helpers already treat them as a lookup contract. */
#define ABOUT_WINDOW_CLASS L"MouseFixAboutWindowClass"
#define STATS_WINDOW_CLASS L"MouseFixStatsWindowClass"

/* ID_ABOUT_STORE is private to about_window.c: the store button exists only
   when AboutWindowInfo.show_store is true. The numeric value is duplicated
   here on purpose so the smoke test stays independent of that file. */
#define ID_ABOUT_STORE 2003

/* A worker waits at most 5 s for its window; the main thread waits a little
   longer for the worker once the modal loop returns. BM_CLICK delivers its
   synthetic button messages asynchronously, so the reset callback gets its own
   short budget. The watchdog budget must outlast the slowest legitimate failing
   run (a window that never appears costs the 5 s wait in each of the three
   scenes, and a stuck worker adds its join) so TIMEOUT never preempts a real
   FAIL summary; the normal scenes finish in well under a second. */
#define WINDOW_WAIT_MS 5000
#define WORKER_JOIN_MS 6000
#define RESET_WAIT_MS 2000
#define WATCHDOG_MS 30000
#define POLL_MS 10

/* Statistics layout geometry from ui_geometry.h, at the 96-DPI reference. The
   1.0.15 truncation fix (Spec §11.9) needs the usable width of a type
   description: it sits at x=40 while the right-aligned percentage column starts
   at (W-24)-100=346, so at 96 DPI the text gets 346-8-40=298 px. The smoke
   duplicates these numbers on purpose (it links no layout header) and derives
   the budget from the controls' actual rects, not from this arithmetic. The
   probe must compose the values exactly like ui_make_stats_layout() (separate
   MulDiv per term) or 125% DPI rounding moves the row tops by a pixel. */
#define STATS_TYPE_ROWS 3
#define STATS_WIDTH 470
#define STATS_MARGIN 24
#define STATS_TYPE_COLUMN_WIDTH 100
#define STATS_DESC_LEFT 40
#define STATS_ROW_TOP 136
#define STATS_ROW_STEP 46
#define STATS_DESC_TOP_OFFSET 18
#define STATS_DESC_PERCENT_GAP 8

static int g_checks;
static int g_failures;
static DWORD g_main_thread_id;
static volatile LONG g_reset_calls;
static volatile LONG g_done;

static void check(bool condition, const char *name)
{
    g_checks++;
    if (condition)
    {
        printf("PASS: %s\n", name);
        return;
    }
    g_failures++;
    printf("FAIL: %s\n", name);
}

/* True only for windows this process created. A real MouseFix instance can be
   running on the same desktop with the same class name, and the smoke must
   never post WM_CLOSE to it or send it a snapshot pointer. */
static bool window_belongs_to_this_process(HWND hwnd)
{
    DWORD process_id = 0;

    if (!hwnd)
        return false;
    GetWindowThreadProcessId(hwnd, &process_id);
    return process_id == GetCurrentProcessId();
}

typedef struct
{
    const wchar_t *class_name;
    HWND found;
} OwnWindowSearch;

/* EnumWindows callback for find_own_window(): first visible top-level window of
   the requested class whose owning process is this one. Foreign instances are
   skipped, never returned. */
static BOOL CALLBACK find_own_window_proc(HWND hwnd, LPARAM lparam)
{
    OwnWindowSearch *search = (OwnWindowSearch *)lparam;
    wchar_t class_name[64];

    if (!IsWindowVisible(hwnd))
        return TRUE;
    class_name[0] = L'\0';
    if (GetClassNameW(hwnd, class_name, ARRAYSIZE(class_name)) <= 0)
        return TRUE;
    if (_wcsicmp(class_name, search->class_name) != 0)
        return TRUE;
    if (!window_belongs_to_this_process(hwnd))
        return TRUE;
    search->found = hwnd;
    return FALSE;
}

static HWND find_own_window(const wchar_t *class_name)
{
    OwnWindowSearch search;

    search.class_name = class_name;
    search.found = NULL;
    EnumWindows(find_own_window_proc, (LPARAM)&search);
    return search.found;
}

static HWND wait_for_window(const wchar_t *class_name)
{
    DWORD start = GetTickCount();

    for (;;)
    {
        /* ShowWindow runs only after every child control has been created, so
           a visible own window is also fully populated. */
        HWND hwnd = find_own_window(class_name);

        if (hwnd)
            return hwnd;
        if ((DWORD)(GetTickCount() - start) >= WINDOW_WAIT_MS)
            return NULL;
        Sleep(POLL_MS);
    }
}

/* The window never appeared, so the main thread may be blocked in the window's
   local modal loop forever. A WM_QUIT makes GetMessage return 0, which
   ui_theme_run_modal_loop re-posts and breaks. Any leftover WM_QUIT is drained
   before the next scene, so it cannot break that scene's loop early. */
static void unblock_main_thread(void)
{
    PostThreadMessageW(g_main_thread_id, WM_QUIT, 1, 0);
}

static void drain_quit_messages(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, WM_QUIT, WM_QUIT, PM_REMOVE))
    {
    }
}

/* Last-resort no-hang guard: if a regression ever makes a window stop reacting
   to WM_CLOSE, the main thread would sit in the local modal loop forever. This
   thread converts that into a visible non-zero exit instead of a hung process
   (e.g. a release-evidence run that never finishes). */
static DWORD WINAPI watchdog_thread(LPVOID unused)
{
    DWORD start = GetTickCount();

    (void)unused;
    while (InterlockedCompareExchange(&g_done, 0, 0) == 0)
    {
        if ((DWORD)(GetTickCount() - start) >= WATCHDOG_MS)
        {
            printf("\nUI smoke: TIMEOUT\n");
            ExitProcess(2);
        }
        Sleep(POLL_MS);
    }
    return 0;
}

typedef struct
{
    int count;
} ButtonCount;

/* Class names of system controls are case-insensitive even though
   GetClassNameW returns the registered spelling ("Button"). The enumeration is
   scoped to a parent window that is already verified to belong to this process,
   so the child controls are this process's own windows too. */
static BOOL CALLBACK count_buttons_proc(HWND child, LPARAM lparam)
{
    wchar_t class_name[64];
    ButtonCount *count = (ButtonCount *)lparam;

    class_name[0] = L'\0';
    if (GetClassNameW(child, class_name, ARRAYSIZE(class_name)) > 0 &&
        _wcsicmp(class_name, L"Button") == 0)
    {
        count->count++;
    }
    return TRUE;
}

static int count_child_buttons(HWND parent)
{
    ButtonCount count = {0};

    EnumChildWindows(parent, count_buttons_proc, (LPARAM)&count);
    return count.count;
}

static UINT window_dpi(HWND hwnd)
{
    UINT dpi = GetDpiForWindow(hwnd);

    if (dpi == 0)
        dpi = GetDpiForSystem();
    if (dpi == 0)
        dpi = 96;
    return dpi;
}

static void send_dpi_change(HWND hwnd, UINT dpi)
{
    RECT suggested;

    if (!GetWindowRect(hwnd, &suggested))
        SetRect(&suggested, 100, 100, 500, 400);
    SendMessageW(hwnd, WM_DPICHANGED,
                 (WPARAM)(DWORD)MAKELONG((WORD)dpi, (WORD)dpi), (LPARAM)&suggested);
}

/* Step the window through 96 DPI and then 144 DPI and assert the exact scaled
   client size each time (not just "positive"). The 96 step exists so a removed
   WM_DPICHANGED handler fails on high-DPI desktops too: whichever of 96/144
   differs from the window's creation DPI must move the client rect, and both
   resulting sizes are asserted. alternate_height_at_96 is the layout's second
   allowed height (the statistics window's wrapped/no-wrap key-source line),
   or 0 when there is only one layout height. */
static void check_dpi_roundtrip(HWND hwnd, const char *label, int width_at_96,
                                int height_at_96, int alternate_height_at_96)
{
    char name[200];
    RECT client;
    int width_at_144 = MulDiv(width_at_96, 144, 96);
    int height_at_144 = MulDiv(height_at_96, 144, 96);
    int alternate_at_144 = alternate_height_at_96 > 0
                               ? MulDiv(alternate_height_at_96, 144, 96)
                               : 0;

    send_dpi_change(hwnd, 96);
    GetClientRect(hwnd, &client);
    if (alternate_height_at_96 > 0)
    {
        snprintf(name, sizeof(name), "%s: client size %dx%d or %dx%d at 96 DPI",
                 label, width_at_96, height_at_96, width_at_96, alternate_height_at_96);
    }
    else
    {
        snprintf(name, sizeof(name), "%s: client size %dx%d at 96 DPI",
                 label, width_at_96, height_at_96);
    }
    check(client.right == width_at_96 &&
          (client.bottom == height_at_96 ||
           (alternate_height_at_96 > 0 && client.bottom == alternate_height_at_96)),
          name);

    send_dpi_change(hwnd, 144);
    GetClientRect(hwnd, &client);
    if (alternate_height_at_96 > 0)
    {
        snprintf(name, sizeof(name), "%s: client size %dx%d or %dx%d at 144 DPI",
                 label, width_at_144, height_at_144, width_at_144, alternate_at_144);
    }
    else
    {
        snprintf(name, sizeof(name), "%s: client size %dx%d at 144 DPI",
                 label, width_at_144, height_at_144);
    }
    check(client.right == width_at_144 &&
          (client.bottom == height_at_144 ||
           (alternate_height_at_96 > 0 && client.bottom == alternate_at_144)),
          name);

    snprintf(name, sizeof(name), "%s: window still exists after WM_DPICHANGED", label);
    check(IsWindow(hwnd) != FALSE, name);
}

typedef struct
{
    HWND parent;
    UINT dpi;
    HWND desc[STATS_TYPE_ROWS];
    RECT desc_rect[STATS_TYPE_ROWS];
    HWND percent[STATS_TYPE_ROWS];
    RECT percent_rect[STATS_TYPE_ROWS];
} TypeRowProbe;

/* Find the three type-description STATICs and the three percentage STATICs by
   their documented client rects. Both live in the same y band per row (the
   layout places the description at x=40 and the percentage right-aligned in
   the W-124..W-24 column, i.e. x=346..446 at 96 DPI). Rect matching keeps the
   guard independent of the display language and of the copy under test. */
static BOOL CALLBACK probe_type_rows_proc(HWND child, LPARAM lparam)
{
    TypeRowProbe *probe = (TypeRowProbe *)lparam;
    wchar_t class_name[64];
    RECT rect;

    class_name[0] = L'\0';
    if (GetClassNameW(child, class_name, ARRAYSIZE(class_name)) <= 0 ||
        _wcsicmp(class_name, L"Static") != 0)
        return TRUE;
    if (!GetWindowRect(child, &rect))
        return TRUE;
    MapWindowPoints(NULL, probe->parent, (POINT *)&rect, 2);

    for (int i = 0; i < STATS_TYPE_ROWS; i++)
    {
        int desc_left = MulDiv(STATS_DESC_LEFT, (int)probe->dpi, 96);
        int right_edge = MulDiv(STATS_WIDTH, (int)probe->dpi, 96) -
                         MulDiv(STATS_MARGIN, (int)probe->dpi, 96);
        int percent_left = right_edge - MulDiv(STATS_TYPE_COLUMN_WIDTH, (int)probe->dpi, 96);
        /* Same composition as ui_make_stats_layout(): an independent
           MulDiv(row_top + i*step + offset) differs at 125% DPI. */
        int row_top = MulDiv(STATS_ROW_TOP, (int)probe->dpi, 96) +
                      i * MulDiv(STATS_ROW_STEP, (int)probe->dpi, 96) +
                      MulDiv(STATS_DESC_TOP_OFFSET, (int)probe->dpi, 96);

        if (rect.left == desc_left && rect.top == row_top && rect.bottom > rect.top)
        {
            probe->desc[i] = child;
            probe->desc_rect[i] = rect;
        }
        if (rect.left == percent_left && rect.top == row_top && rect.bottom > rect.top)
        {
            probe->percent[i] = child;
            probe->percent_rect[i] = rect;
        }
    }
    return TRUE;
}

/* Pixel width of a STATIC's current text in its own WM_GETFONT font: the same
   GDI extent the layout has to fit inside the description column. */
static int measure_static_text(HWND control)
{
    wchar_t text[128];
    HFONT font;
    HDC hdc;
    HGDIOBJ previous;
    SIZE size;
    int width = 0;

    if (!control)
        return 0;
    if (GetWindowTextW(control, text, ARRAYSIZE(text)) <= 0)
        return 0;
    font = (HFONT)SendMessageW(control, WM_GETFONT, 0, 0);
    hdc = GetDC(control);
    if (!hdc)
        return 0;
    previous = NULL;
    if (font)
    {
        previous = SelectObject(hdc, font);
        if (previous == NULL || previous == HGDI_ERROR)
            previous = NULL;
    }
    if (GetTextExtentPoint32W(hdc, text, (int)wcslen(text), &size))
        width = (int)size.cx;
    if (previous)
        SelectObject(hdc, previous);
    ReleaseDC(control, hdc);
    return width;
}

/* Spec §11.9 truncation guard (C1): each type description is an opaque STATIC
   wide enough to run under the right-aligned percentage column, so the layout
   cannot clip it at the column edge. Assert the measured text width fits the
   real gap between the description's left edge and the percentage's left edge
   minus 8 px. Covers BOTH languages regardless of the host display language:
   the guard saves the displayed text, temporarily installs the localized EN and
   ZH copy (loc_set_language + loc_str), measures each with the STATIC's own
   WM_GETFONT font, and restores the displayed text. It fails on the pre-C1 long
   copy (388 px at 96 DPI) and on any translation that overruns the column. */
static void check_type_description_widths(HWND hwnd, UINT dpi)
{
    static const char *const row_names[STATS_TYPE_ROWS] = {"bounce", "drag", "wheel"};
    static const char *const language_names[2] = {"EN", "ZH"};
    static const LocId desc_ids[STATS_TYPE_ROWS] = {
        LOC_STATS_TYPE_BOUNCE_DESC, LOC_STATS_TYPE_DRAG_DESC, LOC_STATS_TYPE_WHEEL_DESC};
    TypeRowProbe probe;
    wchar_t displayed[128];
    char name[200];

    ZeroMemory(&probe, sizeof(probe));
    probe.parent = hwnd;
    probe.dpi = dpi;
    EnumChildWindows(hwnd, probe_type_rows_proc, (LPARAM)&probe);

    for (int i = 0; i < STATS_TYPE_ROWS; i++)
    {
        int available = (int)probe.percent_rect[i].left -
                        MulDiv(STATS_DESC_PERCENT_GAP, (int)dpi, 96) -
                        (int)probe.desc_rect[i].left;

        displayed[0] = L'\0';
        if (probe.desc[i])
            GetWindowTextW(probe.desc[i], displayed, ARRAYSIZE(displayed));

        for (int lang = 0; lang < 2; lang++)
        {
            int width;
            loc_set_language(lang);
            if (probe.desc[i])
                SetWindowTextW(probe.desc[i], loc_str(desc_ids[i]));
            width = measure_static_text(probe.desc[i]);
            snprintf(name, sizeof(name),
                     "Stats: %s description fits the percent column in %s (%d <= %d px at %u DPI)",
                     row_names[i], language_names[lang], width, available, dpi);
            check(probe.desc[i] != NULL && probe.percent[i] != NULL &&
                  width > 0 && available > 0 && width <= available, name);
        }

        /* Put the real displayed copy back before the next row and before the
           rest of the stats scene runs. */
        if (probe.desc[i])
            SetWindowTextW(probe.desc[i], displayed);
    }
    loc_set_language(-1);
}

static DWORD WINAPI about_store_worker(LPVOID unused)
{
    HWND hwnd;
    HWND store;
    DWORD ex_style;
    int buttons;

    (void)unused;

    hwnd = wait_for_window(ABOUT_WINDOW_CLASS);
    check(hwnd != NULL, "About (show_store=true): window created");
    if (!hwnd)
    {
        unblock_main_thread();
        return 0;
    }

    store = GetDlgItem(hwnd, ID_ABOUT_STORE);
    check(store != NULL && window_belongs_to_this_process(store),
          "About (show_store=true): store control id 2003 exists");

    buttons = count_child_buttons(hwnd);
    check(buttons == 3, "About (show_store=true): exactly three BUTTON children");

    ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    check((ex_style & WS_EX_TOOLWINDOW) != 0,
          "About (show_store=true): WS_EX_TOOLWINDOW set");

    /* The trial variant (trial_line set) is 460x214 at 96 DPI, not 460x188. */
    check_dpi_roundtrip(hwnd, "About (show_store=true)", 460, 214, 0);

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return 0;
}

static DWORD WINAPI about_plain_worker(LPVOID unused)
{
    HWND hwnd;
    int buttons;
    UINT dpi;
    RECT client;
    char name[160];

    (void)unused;

    hwnd = wait_for_window(ABOUT_WINDOW_CLASS);
    check(hwnd != NULL, "About (show_store=false): window created");
    if (!hwnd)
    {
        unblock_main_thread();
        return 0;
    }

    /* GetDlgItem/EnumChildWindows are scoped to the parent already verified to
       be this process's own window. */
    check(GetDlgItem(hwnd, ID_ABOUT_STORE) == NULL,
          "About (show_store=false): store control id 2003 absent");
    buttons = count_child_buttons(hwnd);
    check(buttons == 2, "About (show_store=false): exactly two BUTTON children");

    /* D4: the non-trial About client is 460x188, not the trial 460x214. The
       store scene covers the 214 layout through its DPI roundtrip; this pins
       the plain 188 variant at the window's own DPI. */
    dpi = window_dpi(hwnd);
    GetClientRect(hwnd, &client);
    snprintf(name, sizeof(name),
             "About (show_store=false): client size is 460x188 at %u DPI", dpi);
    check(client.right == MulDiv(460, (int)dpi, 96) &&
          client.bottom == MulDiv(188, (int)dpi, 96), name);

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return 0;
}

/* The reset callback the tray Reset command stands in for: it counts its calls
   and returns a non-empty snapshot, which switches the window out of its
   compact empty state in place. */
static bool reset_callback(void *ctx, StatsSnapshot *next)
{
    (void)ctx;
    InterlockedIncrement(&g_reset_calls);
    ZeroMemory(next, sizeof(*next));
    next->session_total = 110;
    next->cumulative_total = 12345;
    next->type_counts[DEBOUNCE_BLOCK_BOUNCE] = 80;
    next->type_counts[DEBOUNCE_BLOCK_DRAG] = 20;
    next->type_counts[DEBOUNCE_BLOCK_WHEEL] = 10;
    next->button_counts[MOUSE_BUTTON_LEFT] = 90;
    next->button_counts[MOUSE_BUTTON_RIGHT] = 20;
    next->filtering_enabled = true;
    return true;
}

static void build_changed_snapshot(StatsSnapshot *snapshot)
{
    ZeroMemory(snapshot, sizeof(*snapshot));
    snapshot->session_total = 42;
    snapshot->cumulative_total = 98765;
    snapshot->type_counts[DEBOUNCE_BLOCK_BOUNCE] = 30;
    snapshot->type_counts[DEBOUNCE_BLOCK_DRAG] = 10;
    snapshot->type_counts[DEBOUNCE_BLOCK_WHEEL] = 2;
    snapshot->button_counts[MOUSE_BUTTON_LEFT] = 38;
    snapshot->button_counts[MOUSE_BUTTON_MIDDLE] = 4;
    snapshot->filtering_enabled = true;
}

static bool wait_for_reset_count(LONG target)
{
    DWORD start = GetTickCount();

    for (;;)
    {
        if (InterlockedCompareExchange(&g_reset_calls, 0, 0) >= target)
            return true;
        if ((DWORD)(GetTickCount() - start) >= RESET_WAIT_MS)
            return false;
        Sleep(POLL_MS);
    }
}

static DWORD WINAPI stats_worker(LPVOID unused)
{
    HWND hwnd;
    HWND button;
    HWND lookup;
    DWORD ex_style;
    LONG calls_before;
    int buttons;
    UINT dpi;
    int empty_height;
    int full_height_a;
    int full_height_b;
    bool refresh_safe;
    RECT empty_client;
    RECT client;
    RECT button_rect;
    StatsSnapshot changed;
    StatsSnapshot empty_snapshot;
    char name[200];

    (void)unused;

    hwnd = wait_for_window(STATS_WINDOW_CLASS);
    check(hwnd != NULL, "Stats: window created");
    if (!hwnd)
    {
        unblock_main_thread();
        return 0;
    }

    ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    check((ex_style & WS_EX_TOOLWINDOW) != 0, "Stats: WS_EX_TOOLWINDOW set");

    /* Empty state: one reset BUTTON child exists in the tree, even though the
       compact layout hides it, and the client size is the 470x166 layout. */
    buttons = count_child_buttons(hwnd);
    check(buttons == 1, "Stats: empty state has exactly one BUTTON child (reset)");

    dpi = window_dpi(hwnd);
    empty_height = MulDiv(166, (int)dpi, 96);
    GetClientRect(hwnd, &empty_client);
    snprintf(name, sizeof(name), "Stats: empty-state client size is %dx%d at %u DPI",
             MulDiv(470, (int)dpi, 96), empty_height, dpi);
    check(empty_client.right == MulDiv(470, (int)dpi, 96) &&
          empty_client.bottom == empty_height, name);

    /* D7 refresh: the compact empty state hides the reset button and collapses
       its layout rect to zero, and BM_CLICK needs a client rect to hit-test its
       synthetic click. Refresh the open window with a non-empty snapshot (the
       same path the tray Reset command uses), which must switch it to the full
       layout in place. The product API now ignores a window it does not own
       (the PID guard in stats_window_refresh_if_open), but keep the smoke's own
       lookup check: the stack snapshot may only be handed to this process's
       window, and the check still proves FindWindowW resolves to it. */
    lookup = FindWindowW(STATS_WINDOW_CLASS, NULL);
    refresh_safe = window_belongs_to_this_process(lookup) && lookup == hwnd;
    check(refresh_safe, "Stats: refresh lookup resolves to this process's window");
    if (refresh_safe)
    {
        build_changed_snapshot(&changed);
        stats_window_refresh_if_open(&changed);
    }
    check(IsWindow(hwnd) != FALSE, "Stats: window survives stats_window_refresh_if_open");

    /* The refresh must be effective, not a no-op: the client height has to move
       from the empty layout to the full one (470x406, or 470x424 when the
       key-source line wraps) at the same DPI, and the width is unchanged. */
    full_height_a = MulDiv(406, (int)dpi, 96);
    full_height_b = MulDiv(424, (int)dpi, 96);
    GetClientRect(hwnd, &client);
    snprintf(name, sizeof(name),
             "Stats: refresh moves the client height from %d to %d/%d at %u DPI",
             empty_height, full_height_a, full_height_b, dpi);
    check(client.right == MulDiv(470, (int)dpi, 96) &&
          client.bottom != empty_height &&
          (client.bottom == full_height_a || client.bottom == full_height_b), name);

    /* C1: the three type descriptions are visible in the full state; the text
       must fit beside the right-aligned percentage column. Runs before the DPI
       roundtrip so the natural window DPI is the reference. */
    check_type_description_widths(hwnd, dpi);

    button = FindWindowExW(hwnd, NULL, L"BUTTON", NULL);
    check(button != NULL && window_belongs_to_this_process(button),
          "Stats: reset button exists after refresh");
    if (button)
    {
        calls_before = InterlockedCompareExchange(&g_reset_calls, 0, 0);
        SendMessageW(button, BM_CLICK, 0, 0);
        check(wait_for_reset_count(calls_before + 1) &&
              InterlockedCompareExchange(&g_reset_calls, 0, 0) == calls_before + 1,
              "Stats: BM_CLICK ran the reset callback once");
        check(IsWindow(hwnd) != FALSE, "Stats: window stays open after reset");
    }

    /* The reset callback keeps the window in the full state, so the DPI checks
       use the full layout height (406, or 424 with a wrapped key-source line). */
    check_dpi_roundtrip(hwnd, "Stats", 470, 406, 424);

    /* D7 full->empty direction, the tray-reset direction that was missing: send
       a zero snapshot in place and require the compact layout back. Force 96 DPI
       first so the expected client size is the exact 470x166 reference; the
       check_dpi_roundtrip above leaves the synthetic layout at 144. */
    send_dpi_change(hwnd, 96);
    ZeroMemory(&empty_snapshot, sizeof(empty_snapshot));
    stats_window_refresh_if_open(&empty_snapshot);
    GetClientRect(hwnd, &client);
    check(client.right == 470 && client.bottom == 166,
          "Stats: refresh back to empty restores the compact 470x166 client at 96 DPI");
    button = FindWindowExW(hwnd, NULL, L"BUTTON", NULL);
    ZeroMemory(&button_rect, sizeof(button_rect));
    if (button)
        GetWindowRect(button, &button_rect);
    check(button != NULL &&
          (IsWindowVisible(button) == FALSE ||
           (button_rect.right == button_rect.left && button_rect.bottom == button_rect.top)),
          "Stats: reset button hidden or collapsed after refresh to empty");

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return 0;
}

/* Join the scene's worker. A timeout is a failure and is turned into a
   deterministic one so a stuck worker cannot hang the smoke process. */
static bool join_worker(HANDLE worker)
{
    DWORD wait = WaitForSingleObject(worker, WORKER_JOIN_MS);

    if (wait != WAIT_OBJECT_0)
    {
        TerminateThread(worker, 1);
        CloseHandle(worker);
        return false;
    }
    CloseHandle(worker);
    return true;
}

static void run_about_scenario(bool show_store)
{
    const char *label = show_store ? "About (show_store=true)" : "About (show_store=false)";
    char name[160];
    AboutWindowInfo info;
    AboutAction action;
    HANDLE worker;
    bool joined;

    ZeroMemory(&info, sizeof(info));
    info.version_line = L"Version 1.0.15 \u00B7 Portable";
    info.trial_line = show_store ? L"Trial \u00B7 7 days left" : NULL;
    info.show_store = show_store;

    drain_quit_messages();
    worker = CreateThread(NULL, 0, show_store ? about_store_worker : about_plain_worker,
                          NULL, 0, NULL);
    if (!worker)
    {
        check(false, "About: worker thread created");
        return;
    }

    action = about_window_show(NULL, &info);
    joined = join_worker(worker);

    snprintf(name, sizeof(name), "%s: about_window_show returned ABOUT_ACTION_NONE", label);
    check(action == ABOUT_ACTION_NONE, name);
    snprintf(name, sizeof(name), "%s: worker finished (window closed)", label);
    check(joined, name);
}

static void run_stats_scenario(void)
{
    StatsSnapshot empty;
    HANDLE worker;
    bool shown;
    bool joined;

    ZeroMemory(&empty, sizeof(empty));
    InterlockedExchange(&g_reset_calls, 0);

    drain_quit_messages();
    worker = CreateThread(NULL, 0, stats_worker, NULL, 0, NULL);
    if (!worker)
    {
        check(false, "Stats: worker thread created");
        return;
    }

    shown = stats_window_show(NULL, &empty, reset_callback, NULL);
    joined = join_worker(worker);

    check(shown, "Stats: stats_window_show returned true");
    check(joined, "Stats: worker finished (window closed)");
    check(InterlockedCompareExchange(&g_reset_calls, 0, 0) == 1,
          "Stats: reset callback ran exactly once");
}

int main(void)
{
    HANDLE watchdog;

    setvbuf(stdout, NULL, _IONBF, 0);
    g_main_thread_id = GetCurrentThreadId();

    printf("MouseFix 1.0.15 About/Stats headless window smoke\n\n");

    watchdog = CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    check(watchdog != NULL, "No-hang watchdog thread started");
    if (watchdog)
        CloseHandle(watchdog);

    run_about_scenario(true);
    run_about_scenario(false);
    run_stats_scenario();

    InterlockedExchange(&g_done, 1);

    printf("\nUI smoke: %d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
