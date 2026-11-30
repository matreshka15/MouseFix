#include "input_target.h"

#include <sddl.h>

#pragma comment(lib, "Advapi32.lib")

static bool get_process_integrity(HANDLE process, DWORD *level)
{
    HANDLE token = NULL;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return false;

    DWORD needed = 0;
    GetTokenInformation(token, TokenIntegrityLevel, NULL, 0, &needed);
    if (needed == 0 || needed > 256)
    {
        CloseHandle(token);
        return false;
    }

    BYTE buffer[256];
    bool ok = GetTokenInformation(token, TokenIntegrityLevel, buffer, needed, &needed) != 0;
    CloseHandle(token);
    if (!ok)
        return false;

    TOKEN_MANDATORY_LABEL *label = (TOKEN_MANDATORY_LABEL *)buffer;
    SID *sid = (SID *)label->Label.Sid;
    if (!sid || !IsValidSid(sid))
        return false;

    UCHAR count = *GetSidSubAuthorityCount(sid);
    if (count == 0)
        return false;

    *level = *GetSidSubAuthority(sid, (DWORD)count - 1);
    return true;
}

static HWND target_window(LONG screen_x, LONG screen_y)
{
    GUITHREADINFO info;
    ZeroMemory(&info, sizeof(info));
    info.cbSize = sizeof(info);
    if (GetGUIThreadInfo(0, &info) && info.hwndCapture)
        return info.hwndCapture;

    POINT point;
    point.x = screen_x;
    point.y = screen_y;
    HWND window = WindowFromPoint(point);
    if (window)
        return window;

    return GetForegroundWindow();
}

bool input_target_allows_injection(LONG screen_x, LONG screen_y)
{
    HWND window = target_window(screen_x, screen_y);
    if (!window)
        return false;

    DWORD target_pid = 0;
    GetWindowThreadProcessId(window, &target_pid);
    if (target_pid == 0)
        return false;

    DWORD current_level = 0;
    if (!get_process_integrity(GetCurrentProcess(), &current_level))
        return false;

    HANDLE target_process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target_pid);
    if (!target_process)
        return false;

    DWORD target_level = 0;
    bool allowed = get_process_integrity(target_process, &target_level) &&
                   input_target_level_allowed(current_level, target_level);
    CloseHandle(target_process);
    return allowed;
}
