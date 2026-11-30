#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#include "debouncer.h"

static DebounceManager g_manager;
static HHOOK g_hook = NULL;
static DWORD g_main_thread = 0;
static volatile LONG g_done = 0;

static LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION &&
        (wParam == WM_LBUTTONDOWN || wParam == WM_LBUTTONUP))
    {
        MSLLHOOKSTRUCT *data = (MSLLHOOKSTRUCT *)lParam;
        MouseEvent event = {0};
        event.button = MOUSE_BUTTON_LEFT;
        event.timestamp = debounce_get_timestamp(&g_manager);
        event.is_down = (wParam == WM_LBUTTONDOWN);
        event.x = data->pt.x;
        event.y = data->pt.y;
        event.is_injected = false;

        if (debounce_process_event(&g_manager, &event))
            return 1;
    }
    return CallNextHookEx(g_hook, code, wParam, lParam);
}

static DWORD WINAPI release_ticker(LPVOID unused)
{
    (void)unused;
    while (!InterlockedCompareExchange(&g_done, 1, 1))
    {
        if (debounce_has_pending_releases(&g_manager))
            debounce_check_deferred_releases(&g_manager);
        Sleep(10);
    }
    return 0;
}

static void send_left(DWORD flags)
{
    INPUT input = {0};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    SendInput(1, &input, sizeof(input));
}

static DWORD WINAPI driver(LPVOID param)
{
    POINT *center = (POINT *)param;
    Sleep(500);
    SetCursorPos(center->x, center->y);
    Sleep(100);
    send_left(MOUSEEVENTF_LEFTDOWN);
    Sleep(350);
    send_left(MOUSEEVENTF_LEFTUP);
    Sleep(700);
    PostThreadMessage(g_main_thread, WM_QUIT, 0, 0);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "usage: elevated_harness <x> <y> <log-path>\n");
        return 2;
    }

    if (!debounce_init(&g_manager))
        return 2;

    debounce_set_monitored(&g_manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&g_manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    debounce_set_smart_drag(&g_manager, MOUSE_BUTTON_LEFT, true);

    POINT center;
    center.x = atol(argv[1]) + 160;
    center.y = atol(argv[2]) + 90;
    g_main_thread = GetCurrentThreadId();

    g_hook = SetWindowsHookExW(WH_MOUSE_LL, HookProc, NULL, 0);
    if (!g_hook)
        return 2;

    HANDLE ticker = CreateThread(NULL, 0, release_ticker, NULL, 0, NULL);
    HANDLE sender = CreateThread(NULL, 0, driver, &center, 0, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    InterlockedExchange(&g_done, 1);
    if (ticker)
    {
        WaitForSingleObject(ticker, 1000);
        CloseHandle(ticker);
    }
    if (sender)
    {
        WaitForSingleObject(sender, 1000);
        CloseHandle(sender);
    }

    UnhookWindowsHookEx(g_hook);
    g_hook = NULL;
    debounce_cleanup(&g_manager);
    return 0;
}
