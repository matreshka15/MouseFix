/*
 * Regression harness for MouseFix 1.0.9 drag-release replay.
 *
 * A real WH_MOUSE_LL hook is installed. The driver injects a drag
 * (down, hold 350ms, up) followed by a click 30ms after the release.
 * MouseFix's state machine sees these as physical events, blocks the
 * release, and must replay "up, down" through the injection thread.
 *
 * Safety:
 *  - The clicks land on a small test window owned by this process, not on
 *    whatever is under the cursor. The cursor is saved and put back.
 *  - The hook is unhooked before one final LEFTUP is injected, so the OS can
 *    never be left thinking the left button is still held.
 *  - If injection ever moves back into the hook callback, the input queue
 *    deadlocks and the watchdog kills this process after 8s, which also
 *    unhooks it.
 *
 * Expected log order:
 *   passed down
 *   blocked up
 *   blocked down
 *   replay up
 *   replay down
 *   passed up
 */

#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "debouncer.h"

#define TARGET_CLASS L"MouseFixReplayTarget"

static DebounceManager g_mgr;
static HHOOK g_hook = NULL;
static HWND g_target = NULL;
static FILE *g_log = NULL;
static CRITICAL_SECTION g_logcs;
static POINT g_saved_cursor;
static POINT g_target_center;
static volatile LONG g_replay_seen = 0;
static volatile LONG g_done = 0;
static volatile LONG g_target_downs = 0;
static volatile LONG g_target_ups = 0;
static int g_seq[16];
static volatile LONG g_seq_len = 0;
static volatile LONG g_send_delay_ms = 0;
static DWORD g_main_thread = 0;
static DWORD g_start_tick = 0;

static void logline(const char *fmt, ...)
{
    if (!g_log)
        return;
    EnterCriticalSection(&g_logcs);
    fprintf(g_log, "+%04lums ", (unsigned long)(GetTickCount() - g_start_tick));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logcs);
}

static LRESULT CALLBACK TargetProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_LBUTTONDOWN:
    {
        LONG n = InterlockedIncrement(&g_seq_len);
        if (n <= 16)
            g_seq[n - 1] = 1;
        InterlockedIncrement(&g_target_downs);
        logline("target: down");
        break;
    }
    case WM_LBUTTONUP:
    {
        LONG n = InterlockedIncrement(&g_seq_len);
        if (n <= 16)
            g_seq[n - 1] = 0;
        InterlockedIncrement(&g_target_ups);
        logline("target: up");
        break;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* The app runs a 15ms timer that flushes deferred releases. Model it here so
   the gated-release path is exercised the same way it runs in the app. */
static DWORD WINAPI release_ticker(LPVOID unused)
{
    (void)unused;
    while (!InterlockedCompareExchange(&g_done, 1, 1))
    {
        if (debounce_has_pending_releases(&g_mgr))
            debounce_check_deferred_releases(&g_mgr);
        Sleep(10);
    }
    return 0;
}

static DWORD WINAPI watchdog(LPVOID unused)
{
    (void)unused;
    for (int i = 0; i < 80; i++)
    {
        Sleep(100);
        if (InterlockedCompareExchange(&g_done, 1, 1))
            return 0;
    }
    logline("WATCHDOG: still running after 8s, terminating");
    SetCursorPos(g_saved_cursor.x, g_saved_cursor.y);
    TerminateProcess(GetCurrentProcess(), 3);
    return 0;
}

static LRESULT CALLBACK HookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_LBUTTONDOWN || wp == WM_LBUTTONUP))
    {
        MSLLHOOKSTRUCT *p = (MSLLHOOKSTRUCT *)lp;

        /* MouseFix's own injected batches carry the magic tag. Everything
           else, including this harness's synthetic driver input, is treated
           as a physical event. */
        if (p->dwExtraInfo == MOUSEFIX_INJECT_MAGIC)
        {
            logline(wp == WM_LBUTTONDOWN ? "replay down" : "replay up");
            InterlockedIncrement(&g_replay_seen);
            return CallNextHookEx(g_hook, code, wp, lp);
        }

        /* Everything else is treated as a physical event. */
        MouseEvent ev = {0};
        ev.button = MOUSE_BUTTON_LEFT;
        ev.timestamp = debounce_get_timestamp(&g_mgr);
        ev.is_down = (wp == WM_LBUTTONDOWN);
        ev.x = p->pt.x;
        ev.y = p->pt.y;
        ev.is_injected = false;

        ButtonDebounceData *d = &g_mgr.buttons[MOUSE_BUTTON_LEFT];
        int prev_state = d->state;
        uint64_t prev_down = d->downTime;

        if (debounce_process_event(&g_mgr, &ev))
        {
            logline(ev.is_down ? "blocked down" : "blocked up");
            logline("  diag prev_state=%d hold_us=%llu dx=%ld dy=%ld now_state=%d",
                    prev_state,
                    (unsigned long long)(ev.timestamp - prev_down),
                    (long)(ev.x - d->downPoint.x),
                    (long)(ev.y - d->downPoint.y),
                    d->state);
            return 1;
        }
        logline(ev.is_down ? "passed down" : "passed up");
        if (!ev.is_down)
            logline("  diag prev_state=%d hold_us=%llu dx=%ld dy=%ld",
                    prev_state,
                    (unsigned long long)(ev.timestamp - prev_down),
                    (long)(ev.x - d->downPoint.x),
                    (long)(ev.y - d->downPoint.y));
    }

    return CallNextHookEx(g_hook, code, wp, lp);
}

static void send_left(DWORD flags)
{
    /* Pin the pointer first so a stray physical move cannot turn the test
       click into a drag. Moving the pointer only produces WM_MOUSEMOVE,
       which the hook ignores. No extra info: this is driver input, not a
       MouseFix replay. */
    SetCursorPos(g_target_center.x, g_target_center.y);
    INPUT in = {0};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    SendInput(1, &in, sizeof(INPUT));
}

/* Injects the same way the app's worker does, but can be slowed on purpose
   so the "physical up arrives before the replay" race is reproducible. */
static UINT WINAPI harness_send(UINT c, LPINPUT p, int s)
{
    LONG d = InterlockedCompareExchange(&g_send_delay_ms, 0, 0);
    if (d > 0)
        Sleep((DWORD)d);
    return SendInput(c, p, s);
}

static int g_race = 0;

static DWORD WINAPI driver(LPVOID unused)
{
    (void)unused;
    Sleep(400);

    if (g_race)
    {
        logline("driver: race drag down");
        send_left(MOUSEEVENTF_LEFTDOWN);
        Sleep(350);
        logline("driver: race drag up (held)");
        send_left(MOUSEEVENTF_LEFTUP);
        Sleep(30);
        logline("driver: race second down");
        send_left(MOUSEEVENTF_LEFTDOWN);
        Sleep(30);
        logline("driver: race second up (must wait for replay)");
        send_left(MOUSEEVENTF_LEFTUP);
        Sleep(2000);
    }
    else
    {
        logline("driver: drag down");
        send_left(MOUSEEVENTF_LEFTDOWN);
        Sleep(350);                   /* > 200ms hold => Smart Drag */
        logline("driver: drag up");
        send_left(MOUSEEVENTF_LEFTUP);
        Sleep(30);                    /* inside the 150ms confirm window */

        logline("driver: click down");
        send_left(MOUSEEVENTF_LEFTDOWN);

        for (int i = 0; i < 200 && InterlockedCompareExchange(&g_replay_seen, 0, 0) < 2; i++)
            Sleep(10);

        Sleep(60);
        logline("driver: click up");
        send_left(MOUSEEVENTF_LEFTUP);

        Sleep(200);
    }

    logline("driver: finished");
    PostThreadMessage(g_main_thread, WM_QUIT, 0, 0);
    return 0;
}

int main(int argc, char **argv)
{
    g_race = argc > 1 && strcmp(argv[1], "race") == 0;

    g_start_tick = GetTickCount();
    InitializeCriticalSection(&g_logcs);
    GetCursorPos(&g_saved_cursor);

    g_log = fopen("replay_harness.log", "w");
    if (!g_log)
        return 2;

    if (!debounce_init(&g_mgr))
    {
        logline("FAIL: debounce_init");
        return 2;
    }

    g_mgr.send_input = harness_send;
    if (g_race)
        InterlockedExchange(&g_send_delay_ms, 300);

    debounce_set_monitored(&g_mgr, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&g_mgr, MOUSE_BUTTON_LEFT, 50, 1, 200);
    debounce_set_smart_drag(&g_mgr, MOUSE_BUTTON_LEFT, true);

    /* Clicks land here instead of on the desktop. */
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = TargetProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = TARGET_CLASS;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    g_target = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                               TARGET_CLASS, L"MouseFix replay target",
                               WS_POPUP, 120, 120, 240, 140,
                               NULL, NULL, wc.hInstance, NULL);
    if (!g_target)
    {
        logline("FAIL: target window");
        return 2;
    }
    ShowWindow(g_target, SW_SHOWNOACTIVATE);
    UpdateWindow(g_target);

    RECT rc;
    GetClientRect(g_target, &rc);
    g_target_center.x = (rc.right - rc.left) / 2;
    g_target_center.y = (rc.bottom - rc.top) / 2;
    ClientToScreen(g_target, &g_target_center);
    SetCursorPos(g_target_center.x, g_target_center.y);

    g_main_thread = GetCurrentThreadId();
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, HookProc, NULL, 0);
    if (!g_hook)
    {
        logline("FAIL: SetWindowsHookEx");
        return 2;
    }

    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    CreateThread(NULL, 0, release_ticker, NULL, 0, NULL);
    CreateThread(NULL, 0, driver, NULL, 0, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    /* Unhook first, then normalize the button state: an extra LEFTUP when the
       button is already up does nothing, but it clears a held-down state if
       anything went wrong. */
    UnhookWindowsHookEx(g_hook);
    g_hook = NULL;
    send_left(MOUSEEVENTF_LEFTUP);
    SetCursorPos(g_saved_cursor.x, g_saved_cursor.y);
    DestroyWindow(g_target);
    g_target = NULL;

    int seen = InterlockedCompareExchange(&g_replay_seen, 0, 0);
    int downs = InterlockedCompareExchange(&g_target_downs, 0, 0);
    int ups = InterlockedCompareExchange(&g_target_ups, 0, 0);
    int seq_len = InterlockedCompareExchange(&g_seq_len, 0, 0);
    int clean = seq_len == 4 &&
                g_seq[0] == 1 && g_seq[1] == 0 &&
                g_seq[2] == 1 && g_seq[3] == 0;
    int ok = g_race
        ? (clean && downs == 2 && ups == 2 && seen == 3)
        : (clean && downs == 2 && ups == 2 && seen == 2);

    logline(ok ? "RESULT: PASS (replay delivered, click arrived intact)"
               : "RESULT: FAIL");
    logline("mode=%s replay_seen=%d target_down=%d target_up=%d seq_len=%d seq=%d,%d,%d,%d",
            g_race ? "race" : "basic", seen, downs, ups, seq_len,
            seq_len > 0 ? g_seq[0] : -1,
            seq_len > 1 ? g_seq[1] : -1,
            seq_len > 2 ? g_seq[2] : -1,
            seq_len > 3 ? g_seq[3] : -1);

    InterlockedExchange(&g_done, 1);
    debounce_cleanup(&g_mgr);
    fclose(g_log);
    return ok ? 0 : 1;
}
