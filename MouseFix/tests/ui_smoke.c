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
   short budget. The watchdog budget is generous: the three scenes normally
   finish in well under a second. */
#define WINDOW_WAIT_MS 5000
#define WORKER_JOIN_MS 6000
#define RESET_WAIT_MS 2000
#define WATCHDOG_MS 20000
#define POLL_MS 10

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
    StatsSnapshot changed;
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
       layout in place. stats_window_refresh_if_open() does its own unfiltered
       FindWindowW and the product API is not changed in this task, so verify
       that lookup resolves to this process's window before calling it: the
       smoke must never hand a stack snapshot pointer to a foreign instance. */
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
