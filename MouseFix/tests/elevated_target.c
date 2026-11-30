#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define TARGET_CLASS L"MouseFixElevatedTarget"

static FILE *g_log = NULL;

static void log_line(const wchar_t *text)
{
    if (!g_log)
        return;
    fwprintf(g_log, L"%ls\n", text);
    fflush(g_log);
}

static LRESULT CALLBACK TargetProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    (void)wParam;
    (void)lParam;

    switch (message)
    {
    case WM_LBUTTONDOWN:
        log_line(L"DOWN");
        return 0;
    case WM_LBUTTONUP:
        log_line(L"UP");
        return 0;
    case WM_TIMER:
        if (wParam == 1)
        {
            log_line(L"TIMEOUT");
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR command_line, int show)
{
    (void)previous;
    (void)command_line;
    (void)show;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 6)
        return 2;

    const wchar_t *log_path = NULL;
    LONG x = 300;
    LONG y = 240;
    for (int i = 1; i + 1 < argc; i++)
    {
        if (wcscmp(argv[i], L"--log") == 0)
            log_path = argv[++i];
        else if (wcscmp(argv[i], L"--x") == 0)
            x = wcstol(argv[++i], NULL, 10);
        else if (wcscmp(argv[i], L"--y") == 0)
            y = wcstol(argv[++i], NULL, 10);
    }

    if (!log_path || _wfopen_s(&g_log, log_path, L"w, ccs=UTF-8") != 0)
    {
        LocalFree(argv);
        return 2;
    }

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = TargetProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = TARGET_CLASS;
    if (!RegisterClassW(&wc))
        return 2;

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                                TARGET_CLASS,
                                L"MouseFix elevated target",
                                WS_POPUP | WS_VISIBLE | WS_BORDER,
                                x, y, 320, 180,
                                NULL, NULL, instance, NULL);
    if (!hwnd)
        return 2;

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    log_line(L"READY");
    SetTimer(hwnd, 1, 15000, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    log_line(L"EXITING");
    if (g_log)
    {
        fclose(g_log);
        g_log = NULL;
    }
    LocalFree(argv);
    return 0;
}
