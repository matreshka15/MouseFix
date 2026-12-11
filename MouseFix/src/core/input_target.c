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

/* The hook path asks for the same answer on every release. Reading the target
   integrity level means OpenProcess + token queries, so cache the results: the
   own level once, and each target PID for INPUT_TARGET_CACHE_TTL_MS. */
#define INPUT_TARGET_CACHE_ENTRIES 8

typedef struct
{
    DWORD pid;
    DWORD level;
    uint64_t stored_ms;
    bool used;
} target_cache_entry;

static target_cache_entry s_cache[INPUT_TARGET_CACHE_ENTRIES];
static uint64_t (*s_clock)(void) = NULL;
static DWORD s_own_level = 0;
static bool s_own_known = false;

static uint64_t input_target_now_ms(void)
{
    return s_clock ? s_clock() : (uint64_t)GetTickCount64();
}

void input_target_set_clock(uint64_t (*now_ms)(void))
{
    s_clock = now_ms;
}

void input_target_reset_cache(void)
{
    ZeroMemory(s_cache, sizeof(s_cache));
    s_own_known = false;
}

void input_target_cache_store(DWORD pid, DWORD level, uint64_t now_ms)
{
    target_cache_entry *slot = NULL;
    int i;

    for (i = 0; i < INPUT_TARGET_CACHE_ENTRIES; i++)
    {
        if (s_cache[i].used && s_cache[i].pid == pid)
        {
            slot = &s_cache[i];
            break;
        }
    }
    if (!slot)
    {
        for (i = 0; i < INPUT_TARGET_CACHE_ENTRIES; i++)
        {
            if (!s_cache[i].used)
            {
                slot = &s_cache[i];
                break;
            }
        }
    }
    if (!slot)
    {
        /* Full cache: replace the oldest entry, so no entry lives forever. */
        slot = &s_cache[0];
        for (i = 1; i < INPUT_TARGET_CACHE_ENTRIES; i++)
        {
            if (s_cache[i].stored_ms < slot->stored_ms)
                slot = &s_cache[i];
        }
    }

    slot->pid = pid;
    slot->level = level;
    slot->stored_ms = now_ms;
    slot->used = true;
}

bool input_target_cache_lookup(DWORD pid, uint64_t now_ms, DWORD *level)
{
    int i;

    for (i = 0; i < INPUT_TARGET_CACHE_ENTRIES; i++)
    {
        if (!s_cache[i].used || s_cache[i].pid != pid)
            continue;

        /* A clock that steps backwards must not keep an entry alive. */
        if (now_ms < s_cache[i].stored_ms ||
            now_ms - s_cache[i].stored_ms >= INPUT_TARGET_CACHE_TTL_MS)
            return false;

        if (level)
            *level = s_cache[i].level;
        return true;
    }

    return false;
}

/* The own-process level cannot change for the life of this process, so read it
   once. A failure is reported to the caller, which then passes the release. */
static bool get_own_level(DWORD *level)
{
    if (!s_own_known)
    {
        if (!get_process_integrity(GetCurrentProcess(), &s_own_level))
            return false;
        s_own_known = true;
    }

    *level = s_own_level;
    return true;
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
    if (!get_own_level(&current_level))
        return false;

    uint64_t now = input_target_now_ms();
    DWORD target_level = 0;
    if (target_pid == GetCurrentProcessId())
    {
        /* Our own window: same process, so the cached own level is the target. */
        target_level = current_level;
    }
    else if (!input_target_cache_lookup(target_pid, now, &target_level))
    {
        HANDLE target_process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target_pid);
        if (!target_process)
            return false;

        bool read_ok = get_process_integrity(target_process, &target_level);
        CloseHandle(target_process);
        if (!read_ok)
            return false;

        input_target_cache_store(target_pid, target_level, now);
    }

    return input_target_level_allowed(current_level, target_level);
}
