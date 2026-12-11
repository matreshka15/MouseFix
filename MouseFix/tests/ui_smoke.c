/* Headless window-level smoke test for the 1.0.15 About and statistics windows
   (Task 4, design spec D8). The real about_window.c and stats_window.c are
   compiled in: their blocking *_window_show calls run on the main thread while
   a worker thread finds the window by class name, performs the checks and then
   posts WM_CLOSE so the local modal loop can end. No tray icon, low-level hook
   or product install is involved.

   The test uses only public headers plus the documented window class names and
   the store button's private control id. It must not depend on any of the
   windows' static helpers: the point is to exercise the real windows as they
   are assembled for the product, not a reimplementation of them. */

#include <windows.h>
#include <stdbool.h>
#include <stdio.h>
#include <wchar.h>

#include "../src/ui/about_window.h"
#include "../src/ui/stats_window.h"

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
   short budget. */
#define WINDOW_WAIT_MS 5000
#define WORKER_JOIN_MS 6000
#define RESET_WAIT_MS 2000
#define POLL_MS 10

static int g_checks;
static int g_failures;
static DWORD g_main_thread_id;
static volatile LONG g_reset_calls;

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

static HWND wait_for_window(const wchar_t *class_name)
{
    DWORD start = GetTickCount();

    for (;;)
    {
        HWND hwnd = FindWindowW(class_name, NULL);

        /* ShowWindow runs only after every child control has been created, so
           "visible" also means "fully populated". */
        if (hwnd && IsWindowVisible(hwnd))
            return hwnd;
        if ((DWORD)(GetTickCount() - start) >= WINDOW_WAIT_MS)
            return NULL;
        Sleep(POLL_MS);
    }
}

typedef struct
{
    int count;
} ButtonCount;

/* Class names of system controls are case-insensitive even though
   GetClassNameW returns the registered spelling ("Button"). */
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

static void send_dpi_change(HWND hwnd)
{
    RECT suggested;

    if (!GetWindowRect(hwnd, &suggested))
        SetRect(&suggested, 100, 100, 500, 400);
    SendMessageW(hwnd, WM_DPICHANGED, (WPARAM)(DWORD)MAKELONG(144, 144),
                 (LPARAM)&suggested);
}

/* GetClientRect on both sides of WM_DPICHANGED: the handler rebuilds fonts and
   relayouts, so the client size must stay positive and the window must still
   exist. Exact pixel sizes are intentionally not asserted here (the brief only
   requires "no crash, window alive"), which keeps the smoke independent of
   monitor DPI, font metrics and whether the key-source line wraps. */
static void check_dpi_roundtrip(HWND hwnd, const char *label)
{
    char name[160];
    RECT before = {0};
    RECT after = {0};

    GetClientRect(hwnd, &before);
    send_dpi_change(hwnd);
    GetClientRect(hwnd, &after);

    snprintf(name, sizeof(name), "%s: client rect positive before/after WM_DPICHANGED", label);
    check(before.right > 0 && before.bottom > 0 && after.right > 0 && after.bottom > 0, name);

    snprintf(name, sizeof(name), "%s: window still exists after WM_DPICHANGED", label);
    check(IsWindow(hwnd) != FALSE, name);
}

static DWORD WINAPI about_store_worker(LPVOID unused)
{
    HWND hwnd;
    DWORD ex_style;

    (void)unused;

    hwnd = wait_for_window(ABOUT_WINDOW_CLASS);
    check(hwnd != NULL, "About (show_store=true): window created");
    if (!hwnd)
    {
        unblock_main_thread();
        return 0;
    }

    check(GetDlgItem(hwnd, ID_ABOUT_STORE) != NULL,
          "About (show_store=true): store control id 2003 exists");

    ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    check((ex_style & WS_EX_TOOLWINDOW) != 0,
          "About (show_store=true): WS_EX_TOOLWINDOW set");

    check_dpi_roundtrip(hwnd, "About (show_store=true)");

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return 0;
}

static DWORD WINAPI about_plain_worker(LPVOID unused)
{
    HWND hwnd;
    int buttons;

    (void)unused;

    hwnd = wait_for_window(ABOUT_WINDOW_CLASS);
    check(hwnd != NULL, "About (show_store=false): window created");
    if (!hwnd)
    {
        unblock_main_thread();
        return 0;
    }

    check(GetDlgItem(hwnd, ID_ABOUT_STORE) == NULL,
          "About (show_store=false): store control id 2003 absent");
    buttons = count_child_buttons(hwnd);
    check(buttons == 2, "About (show_store=false): exactly two BUTTON children");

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
    DWORD ex_style;
    LONG calls_before;
    int buttons;
    StatsSnapshot changed;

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

    buttons = count_child_buttons(hwnd);
    check(buttons == 1, "Stats: empty state has exactly one BUTTON child (reset)");

    /* D7 refresh: the compact empty state hides the reset button and collapses
       its layout rect to zero, and BM_CLICK needs a client rect to hit-test its
       synthetic click. Refresh the open window with a non-empty snapshot first
       (the same path the tray Reset command uses), which makes the reset button
       visible and hittable without closing; the window must copy the new
       snapshot and survive (no pixel/text assertion, as the brief asks). */
    build_changed_snapshot(&changed);
    stats_window_refresh_if_open(&changed);
    check(IsWindow(hwnd) != FALSE, "Stats: window survives stats_window_refresh_if_open");

    button = FindWindowExW(hwnd, NULL, L"BUTTON", NULL);
    check(button != NULL, "Stats: reset button exists after refresh");
    if (button)
    {
        calls_before = InterlockedCompareExchange(&g_reset_calls, 0, 0);
        SendMessageW(button, BM_CLICK, 0, 0);
        check(wait_for_reset_count(calls_before + 1) &&
              InterlockedCompareExchange(&g_reset_calls, 0, 0) == calls_before + 1,
              "Stats: BM_CLICK ran the reset callback once");
        check(IsWindow(hwnd) != FALSE, "Stats: window stays open after reset");
    }

    check_dpi_roundtrip(hwnd, "Stats");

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
    setvbuf(stdout, NULL, _IONBF, 0);
    g_main_thread_id = GetCurrentThreadId();

    printf("MouseFix 1.0.15 About/Stats headless window smoke\n\n");

    run_about_scenario(true);
    run_about_scenario(false);
    run_stats_scenario();

    printf("\nUI smoke: %d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures == 0 ? 0 : 1;
}
