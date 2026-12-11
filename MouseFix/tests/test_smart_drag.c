#include <stdio.h>
#include <assert.h>
#include <strsafe.h>
#include "../src/core/debouncer.h"
#include "../src/core/settings_migration.h"
#include "../src/utils/review_gate.h"
#include "../src/ui/ui_geometry.h"
#include "../src/ui/about_window.h"
#include "../src/ui/tray_icon.h"
#include "../menu_ids.h"
#include "../src/ui/context_menu.h"
#include "../src/utils/localization.h"
#include "../src/utils/store_license.h"
#include "../src/utils/counter_accumulator.h"
#include "../src/utils/settings_store.h"
#include "../src/core/input_target.h"
#include "../src/ui/shell_worker.h"
#include "../src/ui/ui_format.h"
#include "../src/utils/contact_info.h"

typedef struct
{
    DWORD op;
} notify_call;

static notify_call g_notify_calls[16];
static int g_notify_count = 0;
static DWORD g_notify_fail_op = (DWORD)-1;

static DWORD g_last_nim = 0;
static BOOL WINAPI fake_shell_notify(DWORD msg, PNOTIFYICONDATAW d)
{
    (void)d;
    g_last_nim = msg;
    return TRUE;
}

static BOOL WINAPI stub_notify(DWORD op, PNOTIFYICONDATAW data)
{
    (void)data;
    if (g_notify_count < (int)(sizeof(g_notify_calls) / sizeof(g_notify_calls[0])))
        g_notify_calls[g_notify_count].op = op;
    g_notify_count++;
    return op == g_notify_fail_op ? FALSE : TRUE;
}

static int notify_count(DWORD op)
{
    int count = 0;
    for (int i = 0; i < g_notify_count && i < (int)(sizeof(g_notify_calls) / sizeof(g_notify_calls[0])); i++)
    {
        if (g_notify_calls[i].op == op)
            count++;
    }
    return count;
}

static bool allow_injection(LONG x, LONG y)
{
    (void)x;
    (void)y;
    return true;
}

static bool deny_injection(LONG x, LONG y)
{
    (void)x;
    (void)y;
    return false;
}

static uint64_t g_fake_target_now_ms = 0;

static uint64_t fake_target_now_ms(void)
{
    return g_fake_target_now_ms;
}

/* Signalled by slow_worker when it is about to exit, so the lifecycle test
   waits for the exit instead of sleeping for a guessed duration. */
static HANDLE g_slow_worker_done = NULL;

static DWORD WINAPI slow_worker(LPVOID unused)
{
    (void)unused;
    Sleep(200);
    if (g_slow_worker_done)
        SetEvent(g_slow_worker_done);
    return 0;
}

static int test_count = 0;
static int check_count = 0;
static int pass_count = 0;
static int fail_count = 0;

/* SendInput stubs so the tests never inject real input. */
static UINT stub_send_count = 0;
static UINT WINAPI stub_send(UINT c, LPINPUT p, int s) { (void)p; (void)s; stub_send_count = c; return c; }
static UINT WINAPI stub_send_fail(UINT c, LPINPUT p, int s) { (void)c; (void)p; (void)s; return 0; }

/* Captures a whole batch so the test can check what is queued for injection. */
static INPUT captured_inputs[DEBOUNCE_INJECT_QUEUE_CAP];
static UINT captured_count = 0;
static UINT WINAPI stub_send_capture(UINT c, LPINPUT p, int s)
{
    (void)s;
    captured_count = c;
    for (UINT i = 0; i < c && i < DEBOUNCE_INJECT_QUEUE_CAP; i++)
        captured_inputs[i] = p[i];
    return c;
}

/* Unit tests have no injection thread; the queued batch is read directly. */
static void clear_queue(DebounceManager *manager)
{
    manager->inject_count = 0;
}

/* Records the jobs a shell worker executor runs, in execution order. */
typedef struct
{
    ShellJob jobs[16];
    int count;
} FakeExecutor;

static void fake_executor(void *context, const ShellJob *job)
{
    FakeExecutor *fake = (FakeExecutor *)context;
    if (fake->count < (int)(sizeof(fake->jobs) / sizeof(fake->jobs[0])))
        fake->jobs[fake->count] = *job;
    fake->count++;
}

static void blocking_executor(void *context, const ShellJob *job)
{
    (void)job;
    WaitForSingleObject((HANDLE)context, INFINITE);
}

/* Records jobs, signals when the first one starts, and holds every job until
   the gate opens: lets a test observe the worker mid-batch. */
typedef struct
{
    FakeExecutor fake;
    HANDLE entered;
    HANDLE gate;
} GatedExecutor;

static void gated_executor(void *context, const ShellJob *job)
{
    GatedExecutor *gated = (GatedExecutor *)context;
    if (gated->fake.count < (int)(sizeof(gated->fake.jobs) / sizeof(gated->fake.jobs[0])))
        gated->fake.jobs[gated->fake.count] = *job;
    gated->fake.count++;
    if (gated->fake.count == 1)
        SetEvent(gated->entered);
    WaitForSingleObject(gated->gate, INFINITE);
}

static ShellJob make_shell_job(ShellJobKind kind)
{
    ShellJob job;
    memset(&job, 0, sizeof(job));
    job.kind = kind;
    return job;
}

#define TEST(name) \
    do { printf("\n[TEST] %s\n", name); test_count++; } while(0)

#define CHECK(condition, msg) \
    do { \
        check_count++; \
        if (condition) { \
            printf("  PASS: %s\n", msg); \
            pass_count++; \
        } else { \
            printf("  FAIL: %s\n", msg); \
            fail_count++; \
        } \
    } while(0)

/* A registry fixture that cannot be created because the account cannot write
   HKCU (sandboxed CI, locked-down kiosk) must not fail the run: report SKIP
   and let the guard below skip the fixture body. */
#define REGISTRY_FIXTURE_OK(status, msg)                                  \
    do {                                                                  \
        if ((status) == ERROR_ACCESS_DENIED) {                            \
            printf("  SKIP: %s (access denied)\n", (msg));                \
        } else {                                                          \
            CHECK((status) == ERROR_SUCCESS, (msg));                      \
        }                                                                 \
    } while (0)

/* Copy the ordered conversion-specifier signature out of a printf-style
   format string. The localization test compares the arguments an English UI
   string consumes with the ones its Chinese counterpart consumes without
   comparing the prose, so "%s (%d–%d ms)" and "输入%s的阈值（%d–%d 毫秒）："
   both become "s|d|d|". Flags, width/precision and length modifiers are folded
   into the token, so a future edit cannot hide a mismatch behind a different
   spelling of the same argument. */
static void append_signature_token(wchar_t *out, size_t cap, size_t *used, const wchar_t *token)
{
    size_t i;
    for (i = 0; token[i] != L'\0'; i++)
    {
        if (*used + 1 >= cap)
        {
            out[*used] = L'\0';
            return;
        }
        out[*used] = token[i];
        *used += 1;
    }
    if (*used + 1 >= cap)
    {
        out[*used] = L'\0';
        return;
    }
    out[*used] = L'|';
    *used += 1;
    out[*used] = L'\0';
}

static void format_specifier_signature(const wchar_t *format, wchar_t *out, size_t cap)
{
    size_t used = 0;
    const wchar_t *p;

    if (!out || cap == 0)
        return;
    out[0] = L'\0';

    for (p = format; *p != L'\0'; p++)
    {
        wchar_t length[4] = L"";
        wchar_t token[8];
        size_t n = 0;
        size_t i;

        if (*p != L'%')
            continue;
        p++;
        if (*p == L'%')
            continue; /* a literal percent consumes no vararg */
        while (*p == L'-' || *p == L'+' || *p == L' ' || *p == L'#' || *p == L'0' ||
               (*p >= L'0' && *p <= L'9') || *p == L'.' || *p == L'*')
            p++;

        if (p[0] == L'h' && p[1] == L'h')
        {
            length[0] = L'h';
            length[1] = L'h';
            p += 2;
        }
        else if (p[0] == L'l' && p[1] == L'l')
        {
            length[0] = L'l';
            length[1] = L'l';
            p += 2;
        }
        else if (p[0] == L'I' && p[1] == L'3' && p[2] == L'2')
        {
            length[0] = L'I';
            length[1] = L'3';
            length[2] = L'2';
            p += 3;
        }
        else if (p[0] == L'I' && p[1] == L'6' && p[2] == L'4')
        {
            length[0] = L'I';
            length[1] = L'6';
            length[2] = L'4';
            p += 3;
        }
        else if (p[0] == L'h' || p[0] == L'l' || p[0] == L'I' || p[0] == L'z' ||
                 p[0] == L't' || p[0] == L'j' || p[0] == L'L' || p[0] == L'q')
        {
            length[0] = p[0];
            p += 1;
        }

        if (*p == L'\0')
            break;
        for (i = 0; length[i] != L'\0' && n < ARRAYSIZE(token) - 2; i++)
            token[n++] = length[i];
        token[n++] = *p;
        token[n] = L'\0';
        append_signature_token(out, cap, &used, token);
    }
}

int main(void)
{
    printf("================================================\n");
    printf("Smart Drag Tests\n");
    printf("================================================\n");

    DebounceManager manager;
    if (!debounce_init(&manager))
    {
        printf("Init failed\n");
        return 1;
    }
    manager.can_inject_to_target = allow_injection;

    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);

    /* Test 1: Normal click */
    TEST("Normal click - should not block");
    debounce_reset_statistics(&manager);

    MouseEvent down1 = {0};
    down1.button = MOUSE_BUTTON_LEFT;
    down1.timestamp = 1000000;   /* 1.000s in us */
    down1.is_down = true;
    down1.x = 100;
    down1.y = 100;
    CHECK(!debounce_process_event(&manager, &down1), "DOWN passed");

    MouseEvent up1 = {0};
    up1.button = MOUSE_BUTTON_LEFT;
    up1.timestamp = 1060000;     /* +60ms */
    up1.is_down = false;
    up1.x = 100;
    up1.y = 100;
    CHECK(!debounce_process_event(&manager, &up1), "UP passed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "State back to IDLE");

    /* Test 2: Fast double-click bounce (second down within 50ms) */
    TEST("Fast double-click - bounce should be blocked");
    debounce_reset_statistics(&manager);

    MouseEvent down2a = {0};
    down2a.button = MOUSE_BUTTON_LEFT;
    down2a.timestamp = 2000000;
    down2a.is_down = true;
    down2a.x = 100;
    down2a.y = 100;
    debounce_process_event(&manager, &down2a);

    MouseEvent up2a = {0};
    up2a.button = MOUSE_BUTTON_LEFT;
    up2a.timestamp = 2060000;
    up2a.is_down = false;
    up2a.x = 100;
    up2a.y = 100;
    debounce_process_event(&manager, &up2a);

    MouseEvent down2b = {0};
    down2b.button = MOUSE_BUTTON_LEFT;
    down2b.timestamp = 2080000;   /* +20ms since up */
    down2b.is_down = true;
    down2b.x = 100;
    down2b.y = 100;
    CHECK(debounce_process_event(&manager, &down2b), "Bounce DOWN blocked");

    MouseEvent up2b = {0};
    up2b.button = MOUSE_BUTTON_LEFT;
    up2b.timestamp = 2140000;
    up2b.is_down = false;
    up2b.x = 100;
    up2b.y = 100;
    CHECK(debounce_process_event(&manager, &up2b), "Bounce UP blocked");

    /* Test 3: Long press no move - Smart Drag (200ms hold), slow click. */
    TEST("Long press no move - Smart Drag should trigger");
    debounce_reset_statistics(&manager);

    MouseEvent down3 = {0};
    down3.button = MOUSE_BUTTON_LEFT;
    down3.timestamp = 3000000;
    down3.is_down = true;
    down3.x = 100;
    down3.y = 100;
    debounce_process_event(&manager, &down3);

    MouseEvent up3 = {0};
    up3.button = MOUSE_BUTTON_LEFT;
    up3.timestamp = 3300000;      /* +300ms hold */
    up3.is_down = false;
    up3.x = 100;
    up3.y = 100;
    CHECK(debounce_process_event(&manager, &up3), "UP blocked (holdTime=300ms)");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "State is CONFIRMING");
    CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag, "releaseWasDrag false for a slow click");

    /* A press during a slow-click confirm is replayed: the press time resets. */
    MouseEvent down3b = {0};
    down3b.button = MOUSE_BUTTON_LEFT;
    down3b.timestamp = 3330000;
    down3b.is_down = true;
    down3b.x = 100;
    down3b.y = 100;
    CHECK(debounce_process_event(&manager, &down3b), "Slow-click press swallowed for replay");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "State is PRESSED");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == 3330000, "downTime reset for slow-click replay");

    /* Test 4: Move drag - Smart Drag (distance past 5px threshold) */
    TEST("Press and move - Smart Drag should trigger");
    debounce_reset_statistics(&manager);

    MouseEvent down4 = {0};
    down4.button = MOUSE_BUTTON_LEFT;
    down4.timestamp = 4000000;
    down4.is_down = true;
    down4.x = 100;
    down4.y = 100;
    debounce_process_event(&manager, &down4);

    MouseEvent up4 = {0};
    up4.button = MOUSE_BUTTON_LEFT;
    up4.timestamp = 4100000;      /* +100ms, moved 30px */
    up4.is_down = false;
    up4.x = 130;
    up4.y = 100;
    CHECK(debounce_process_event(&manager, &up4), "UP blocked (dist=30px)");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "State is CONFIRMING");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag, "releaseWasDrag true for a moved drag");

    /* Test 5: Jitter during a drag must not break the drag. */
    TEST("Jitter during a drag does not break it");
    debounce_reset_statistics(&manager);

    MouseEvent down5 = {0};
    down5.button = MOUSE_BUTTON_LEFT;
    down5.timestamp = 5000000;
    down5.is_down = true;
    down5.x = 100;
    down5.y = 100;
    debounce_process_event(&manager, &down5);

    MouseEvent up5 = {0};
    up5.button = MOUSE_BUTTON_LEFT;
    up5.timestamp = 5300000;
    up5.is_down = false;
    up5.x = 200;
    up5.y = 200;
    CHECK(debounce_process_event(&manager, &up5), "Drag release swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "Entered CONFIRMING");

    MouseEvent down5b = {0};
    down5b.button = MOUSE_BUTTON_LEFT;
    down5b.timestamp = 5330000;   /* +30ms jitter */
    down5b.is_down = true;
    down5b.x = 200;
    down5b.y = 200;
    CHECK(debounce_process_event(&manager, &down5b), "Jitter press swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "State back to PRESSED");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == 5000000, "downTime unchanged");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downPoint.x == 100 &&
          manager.buttons[MOUSE_BUTTON_LEFT].downPoint.y == 100, "downPoint unchanged");

    /* Test 6: Confirm window - releases at 150ms, not before */
    TEST("Confirm window - release on time");
    debounce_reset_statistics(&manager);

    /* Pin the clock so the boundaries do not depend on how fast the machine
       reaches the check after stamping confirmStartTime. */
    manager.use_test_time = true;
    manager.test_time_us = 1000000;

    /* Past the 150ms window: the release is queued, but the button stays
       CONFIRMING until the injector worker confirms the up is on the wire. */
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
    manager.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 1000000 - 151000; /* 151ms ago in us */
    debounce_check_deferred_releases(&manager);
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
          "Still CONFIRMING while the release is queued");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "Release marked queued");
    {
        DebounceInjectEntry batch[1];
        memset(batch, 0, sizeof(batch));
        batch[0].button = MOUSE_BUTTON_LEFT;
        batch[0].kind = DEBOUNCE_INJECT_PENDING_RELEASE;
        batch[0].release_serial = manager.buttons[MOUSE_BUTTON_LEFT].releaseSerial;
        CHECK(manager.inject_count >= 1 &&
              manager.inject_queue[manager.inject_count - 1].release_serial ==
                  manager.buttons[MOUSE_BUTTON_LEFT].releaseSerial,
              "Queued release carries the current gate generation");
        debounce_complete_injection(&manager, batch, 1, true);
    }
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
          "Released after the worker confirms");

    /* Inside the 150ms window: should hold */
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
    manager.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 1000000 - 149000; /* 149ms ago in us */
    debounce_check_deferred_releases(&manager);
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "Still CONFIRMING before 150ms");
    manager.use_test_time = false;

    /* Test 7: Presets set all six thresholds and match back */
    TEST("Presets apply and match");
    for (int i = 0; i < DEBOUNCE_PRESET_COUNT; i++)
    {
        debounce_apply_preset(&manager, &DEBOUNCE_PRESETS[i]);
        CHECK(debounce_matches_preset(&manager, &DEBOUNCE_PRESETS[i]), "Preset matches after apply");
    }

    debounce_apply_preset(&manager, &DEBOUNCE_PRESETS[DEBOUNCE_PRESET_DEFAULT]);
    debounce_set_threshold(&manager, MOUSE_BUTTON_RIGHT, 77, 1, 200);
    CHECK(!debounce_matches_preset(&manager, &DEBOUNCE_PRESETS[DEBOUNCE_PRESET_DEFAULT]),
          "Edited threshold breaks the match");

    /* Test 8: A filtered press counts once, not once per blocked event */
    TEST("Statistics count one block per filtered press");
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_IDLE;
    debounce_reset_statistics(&manager);

    MouseEvent down7 = {0};
    down7.button = MOUSE_BUTTON_LEFT;
    down7.timestamp = 7000000;
    down7.is_down = true;
    down7.x = 100;
    down7.y = 100;
    debounce_process_event(&manager, &down7);

    MouseEvent up7 = {0};
    up7.button = MOUSE_BUTTON_LEFT;
    up7.timestamp = 7060000;
    up7.is_down = false;
    up7.x = 100;
    up7.y = 100;
    debounce_process_event(&manager, &up7);

    MouseEvent down7b = {0};
    down7b.button = MOUSE_BUTTON_LEFT;
    down7b.timestamp = 7080000;   /* +20ms since up */
    down7b.is_down = true;
    down7b.x = 100;
    down7b.y = 100;
    CHECK(debounce_process_event(&manager, &down7b), "Bounce DOWN blocked");

    MouseEvent up7b = {0};
    up7b.button = MOUSE_BUTTON_LEFT;
    up7b.timestamp = 7140000;
    up7b.is_down = false;
    up7b.x = 100;
    up7b.y = 100;
    CHECK(debounce_process_event(&manager, &up7b), "Bounce UP blocked");
    CHECK(debounce_get_total_blocks(&manager) == 1, "One block counted for the pair");
    CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1, "Per-button count is one");

    /* Test 9: Out-of-range button ids must not touch memory */
    TEST("Out-of-range button is ignored");
    MouseEvent bad_negative = {0};
    bad_negative.button = MOUSE_BUTTON_UNKNOWN;
    bad_negative.timestamp = 9000000;
    bad_negative.is_down = true;
    CHECK(!debounce_process_event(&manager, &bad_negative), "Negative button passes through");

    MouseEvent bad_high = {0};
    bad_high.button = MOUSE_BUTTON_COUNT;
    bad_high.timestamp = 9000000;
    bad_high.is_down = true;
    CHECK(!debounce_process_event(&manager, &bad_high), "Button == COUNT passes through");

    /* Test 10: Reset must not leave a held-back release behind */
    TEST("Reset statistics clears a pending confirm");
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
    debounce_reset_statistics(&manager);
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "CONFIRMING cleared by reset");
    CHECK(debounce_get_total_blocks(&manager) == 0, "Counts cleared");

    /* Test 11: Two consecutive jitters, drag survives both */
    TEST("Two consecutive jitters, drag survives");
    debounce_reset_statistics(&manager);

    MouseEvent down11 = {0};
    down11.button = MOUSE_BUTTON_LEFT;
    down11.timestamp = 11000000;
    down11.is_down = true;
    down11.x = 100;
    down11.y = 100;
    debounce_process_event(&manager, &down11);

    MouseEvent up11 = {0};
    up11.button = MOUSE_BUTTON_LEFT;
    up11.timestamp = 11300000;
    up11.is_down = false;
    up11.x = 300;
    up11.y = 300;
    debounce_process_event(&manager, &up11);

    MouseEvent down11b = {0};
    down11b.button = MOUSE_BUTTON_LEFT;
    down11b.timestamp = 11330000;
    down11b.is_down = true;
    down11b.x = 300;
    down11b.y = 300;
    debounce_process_event(&manager, &down11b);

    MouseEvent up11b = {0};
    up11b.button = MOUSE_BUTTON_LEFT;
    up11b.timestamp = 11360000;
    up11b.is_down = false;
    up11b.x = 301;
    up11b.y = 300;
    CHECK(debounce_process_event(&manager, &up11b), "First jitter release swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "Still dragging after first jitter");

    MouseEvent down11c = {0};
    down11c.button = MOUSE_BUTTON_LEFT;
    down11c.timestamp = 11390000;
    down11c.is_down = true;
    down11c.x = 301;
    down11c.y = 301;
    CHECK(debounce_process_event(&manager, &down11c), "Second jitter press swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "State is PRESSED");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == 11000000, "downTime still original after two jitters");

    /* Test 12: Right button has drag protection off by default */
    TEST("Right button: drag protection off by default");
    debounce_reset_statistics(&manager);
    manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_IDLE;

    MouseEvent down12 = {0};
    down12.button = MOUSE_BUTTON_RIGHT;
    down12.timestamp = 12000000;
    down12.is_down = true;
    down12.x = 100;
    down12.y = 100;
    debounce_process_event(&manager, &down12);

    MouseEvent up12 = {0};
    up12.button = MOUSE_BUTTON_RIGHT;
    up12.timestamp = 12300000;
    up12.is_down = false;
    up12.x = 300;
    up12.y = 300;
    CHECK(!debounce_process_event(&manager, &up12), "Right-button move release passes through");
    CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE, "Right button not CONFIRMING");

    /* Test 13 was removed: production uses debounce_flush_all_ups on exit. */

    /* Test 14: Disabling a button clears its state */
    TEST("Disabling a button clears its state");
    debounce_reset_statistics(&manager);
    manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
    manager.buttons[MOUSE_BUTTON_RIGHT].releaseWasDrag = true;
    debounce_set_monitored(&manager, MOUSE_BUTTON_RIGHT, false);
    CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE, "State cleared to IDLE");
    CHECK(!manager.buttons[MOUSE_BUTTON_RIGHT].isMonitored, "Button disabled");
    debounce_set_monitored(&manager, MOUSE_BUTTON_RIGHT, true);

    /* Test 15: SendInput failure resets the buttons and compensates each one */
    TEST("SendInput failure resets the button state");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    manager.send_input = stub_send_fail;
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
    manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_PRESSED;
    DebounceInjectEntry failed[2];
    memset(failed, 0, sizeof(failed));
    failed[0].button = MOUSE_BUTTON_LEFT;
    failed[0].kind = DEBOUNCE_INJECT_NORMAL;
    failed[0].input.type = INPUT_MOUSE;
    failed[0].input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    failed[1].button = MOUSE_BUTTON_RIGHT;
    failed[1].kind = DEBOUNCE_INJECT_NORMAL;
    failed[1].input.type = INPUT_MOUSE;
    failed[1].input.mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    CHECK(!debounce_inject_events(&manager, failed, 2), "Failed injection returns false");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE &&
          manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
          "Failed injection resets button to IDLE");
    CHECK(manager.inject_count == 2 &&
          manager.inject_queue[0].kind == DEBOUNCE_INJECT_NORMAL &&
          manager.inject_queue[1].kind == DEBOUNCE_INJECT_NORMAL &&
          manager.inject_queue[0].button == MOUSE_BUTTON_LEFT &&
          manager.inject_queue[1].button == MOUSE_BUTTON_RIGHT,
          "one compensating UP per affected button");
    manager.send_input = NULL;
    clear_queue(&manager);

    /* A refused compensation is dropped, not retried: the state reset still
       happens, so the software agrees with an OS that saw no release. */
    TEST("A refused compensation only resets the button");
    {
        clear_queue(&manager);
        manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;
        manager.droppedBatches = 0;
        manager.buttons[MOUSE_BUTTON_MIDDLE].state = BTN_STATE_PRESSED;
        DebounceInjectEntry full[1];
        memset(full, 0, sizeof(full));
        full[0].button = MOUSE_BUTTON_MIDDLE;
        full[0].kind = DEBOUNCE_INJECT_NORMAL;
        full[0].input.type = INPUT_MOUSE;
        full[0].input.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
        manager.send_input = stub_send_fail;
        CHECK(!debounce_inject_events(&manager, full, 1),
              "the injection fails with a full queue");
        CHECK(manager.buttons[MOUSE_BUTTON_MIDDLE].state == BTN_STATE_IDLE,
              "the button is reset even when the compensation cannot be queued");
        CHECK(manager.inject_count == DEBOUNCE_INJECT_QUEUE_CAP,
              "no compensation is forced into a full queue");
        CHECK(manager.droppedBatches == 1, "the refused compensation counts as dropped");
        manager.send_input = NULL;
        clear_queue(&manager);
    }

    /* A failed replay batch is one button's batch: the replayed press never
       reached the target, so the button is reset and compensated once even
       though the batch carries two entries for it. */
    TEST("A failed replay batch compensates once");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "replay failure init");
        clear_queue(&m);
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
        m.buttons[MOUSE_BUTTON_LEFT].replayInflight = true;
        m.buttons[MOUSE_BUTTON_LEFT].upGated = true;
        DebounceInjectEntry replay[2];
        memset(replay, 0, sizeof(replay));
        replay[0].button = MOUSE_BUTTON_LEFT;
        replay[0].kind = DEBOUNCE_INJECT_NORMAL;
        replay[0].input.type = INPUT_MOUSE;
        replay[0].input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        replay[1].button = MOUSE_BUTTON_LEFT;
        replay[1].kind = DEBOUNCE_INJECT_REPLAY_END;
        replay[1].input.type = INPUT_MOUSE;
        replay[1].input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        m.send_input = stub_send_fail;
        CHECK(!debounce_inject_events(&m, replay, 2), "the replay send fails");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE &&
              !m.buttons[MOUSE_BUTTON_LEFT].replayInflight &&
              !m.buttons[MOUSE_BUTTON_LEFT].upGated,
              "the failed replay resets the button");
        CHECK(m.inject_count == 1 && m.inject_queue[0].kind == DEBOUNCE_INJECT_NORMAL,
              "the failed replay queues one compensating UP");
        debounce_complete_injection(&m, replay, 2, false);
        CHECK(m.inject_count == 1, "the replay completion adds no second UP");
        m.send_input = NULL;
        debounce_cleanup(&m);
    }

    /* Test 16: cleanup then flush/has-pending must not crash. This is the
       shutdown-after-failed-init path: InitializeApp failed, debounce_cleanup
       already deleted the critical section, and ShutdownApp still calls flush. */
    TEST("Cleanup then flush/has-pending is safe");
    {
        DebounceManager m;
        debounce_init(&m);
        m.send_input = stub_send_capture;               /* never touch real input */
        captured_count = 0;
        debounce_cleanup(&m);
        debounce_flush_all_ups(&m);
        CHECK(!debounce_has_pending_releases(&m), "has_pending false after cleanup");
    }

    /* A worker that exits between main's stop timeout and the cleanup's
       second stop can still have held buttons: cleanup must flush them before
       it frees the event/locks the flush path uses. */
    TEST("Cleanup flushes held buttons after a late worker exit");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "cleanup flush init");
        clear_queue(&m);
        m.send_input = stub_send_capture;               /* never touch real input */
        captured_count = 0;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;

        HANDLE gate = CreateEventW(NULL, TRUE, TRUE, NULL);  /* worker just exited */
        m.inject_thread = gate;                              /* fake thread handle */
        debounce_cleanup(&m);

        CHECK(captured_count == MOUSE_BUTTON_COUNT - 1, "one UP per button is sent");
        CHECK(m.inject_thread == NULL, "the stopped worker handle is closed");
    }

    /* The review prompt is deferred while any button is mid-gesture, so a
       dragged selection or a held release is never interrupted. */
    TEST("Any-button activity tells the review gate the user is busy");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "activity init");
        CHECK(!debounce_any_button_active(&m), "idle manager is not busy");
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
        CHECK(debounce_any_button_active(&m), "held button is busy");
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_IDLE;
        m.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        CHECK(debounce_any_button_active(&m), "confirming button is busy");
        m.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_IDLE;
        m.buttons[MOUSE_BUTTON_MIDDLE].upGated = true;
        CHECK(debounce_any_button_active(&m), "gated release is busy");
        m.buttons[MOUSE_BUTTON_MIDDLE].upGated = false;
        m.buttons[MOUSE_BUTTON_X1].replayInflight = true;
        CHECK(debounce_any_button_active(&m), "replay in flight is busy");
        m.buttons[MOUSE_BUTTON_X1].replayInflight = false;
        CHECK(!debounce_any_button_active(&m), "back to idle is not busy");
        debounce_cleanup(&m);
    }

    /* Test 17: Store license mapping - trial / full / expired / unknown. */
    TEST("Store license state mapping");
    CHECK(store_license_resolve(true, true, true) == STORE_LICENSE_TRIAL, "Active trial maps to TRIAL");
    CHECK(store_license_resolve(true, true, false) == STORE_LICENSE_FULL, "Purchased (active, not trial) maps to FULL");
    CHECK(store_license_resolve(true, false, false) == STORE_LICENSE_EXPIRED, "Trial over (inactive) maps to EXPIRED");
    CHECK(store_license_resolve(true, false, true) == STORE_LICENSE_EXPIRED, "Inactive trial still EXPIRED");
    CHECK(store_license_resolve(false, true, false) == STORE_LICENSE_UNKNOWN, "Failed query maps to UNKNOWN");

    /* Startup license query gives up after the timeout so a hung Store call
       cannot keep the review prompt blocked forever. This is the same state
       machine the production WM_TIMER case 3 uses. */
    TEST("Startup license query watch gives up after 15s");
    {
        StoreQueryWatch watch = {false, 0};
        store_query_watch_begin(&watch, 1000);
        CHECK(!store_query_watch_should_give_up(&watch, 15999, 15000), "still waiting before 15s");
        CHECK(store_query_watch_should_give_up(&watch, 16000, 15000), "gives up at 15s");
        store_query_watch_end(&watch);
        CHECK(!store_query_watch_should_give_up(&watch, 99000, 15000), "an answered query never gives up");
        store_query_watch_begin(&watch, 5000);
        CHECK(store_query_watch_should_give_up(&watch, 20000, 15000), "gives up relative to its own start");
    }

    TEST("Cumulative block accounting survives a statistics reset");
    {
        CHECK(cumulative_blocks_next(0, 0, 5) == 5, "fresh run counts five");
        CHECK(cumulative_blocks_next(5, 5, 7) == 7, "only the new blocks are added");
        CHECK(cumulative_blocks_next(7, 100, 3) == 7, "a statistics reset adds nothing");
        CHECK(cumulative_blocks_next(7, 3, 6) == 10, "counting resumes after the reset baseline");
    }

    /* The old 32-char buffer truncated the English trial label (37 chars
       before the terminator). Both languages must fit the 64-char buffer. */
    TEST("Trial menu label fits its buffer in both languages");
    {
        wchar_t buf[64];
        loc_set_language(0);
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 7), "EN trial label fits");
        CHECK(wcslen(buf) < ARRAYSIZE(buf), "EN label is null-terminated in bounds");
        CHECK(wcsstr(buf, L"Buy full version") != NULL, "EN label keeps the call to action");
        {
            wchar_t tiny[8];
            CHECK(!context_menu_format_trial_text(tiny, ARRAYSIZE(tiny), 7),
                  "a buffer too small reports failure");
        }
        loc_set_language(1);
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 7), "ZH trial label fits");
        CHECK(wcslen(buf) < ARRAYSIZE(buf), "ZH label is null-terminated in bounds");
        loc_set_language(-1);
    }

    /* Copy spec §3.2/§3.3: every About/statistics string exists in both
       languages with the agreed verbatim copy. Comparing the whole string, not
       just non-emptiness, pins punctuation (U+2026 ellipsis, the " · "
       separator) and the exact wording against future drift. */
    TEST("About and statistics strings match the spec in both languages");
    {
        static const struct
        {
            LocId id;
            const char *name;
            const wchar_t *en;
            const wchar_t *zh;
        } expected[] = {
            {LOC_ABOUT_MENU, "LOC_ABOUT_MENU", L"About MouseFix…", L"关于 MouseFix…"},
            {LOC_ABOUT_WINDOW_TITLE, "LOC_ABOUT_WINDOW_TITLE", L"About MouseFix", L"关于 MouseFix"},
            {LOC_ABOUT_VERSION_FMT, "LOC_ABOUT_VERSION_FMT", L"Version %s · %s", L"版本 %s · %s"},
            {LOC_ABOUT_CHANNEL_STORE, "LOC_ABOUT_CHANNEL_STORE", L"Microsoft Store", L"Microsoft Store 版"},
            {LOC_ABOUT_CHANNEL_PORTABLE, "LOC_ABOUT_CHANNEL_PORTABLE", L"Portable", L"便携版"},
            {LOC_ABOUT_COPY_DIAG, "LOC_ABOUT_COPY_DIAG", L"Copy diagnostics", L"复制诊断信息"},
            {LOC_ABOUT_OPEN_STORE, "LOC_ABOUT_OPEN_STORE", L"Buy in store", L"前往购买"},
            {LOC_ABOUT_COPY_DONE, "LOC_ABOUT_COPY_DONE", L"Diagnostics copied to clipboard.",
             L"诊断信息已复制到剪贴板。"},
            {LOC_ABOUT_COPY_FAILED, "LOC_ABOUT_COPY_FAILED", L"Copy failed. Try again.", L"复制失败，请重试。"},
            {LOC_STATS_MENU_FMT, "LOC_STATS_MENU_FMT", L"Cumulative blocked: %s…",
             L"累计拦截 %s 次…"},
            {LOC_STATS_TITLE, "LOC_STATS_TITLE", L"Blocking statistics", L"拦截统计"},
            {LOC_STATS_SESSION_LABEL, "LOC_STATS_SESSION_LABEL", L"Blocked this session",
             L"本次运行被拦截的事件"},
            {LOC_STATS_CUMULATIVE_FMT, "LOC_STATS_CUMULATIVE_FMT", L"Cumulative blocked: %s",
             L"累计拦截 %s 次"},
            {LOC_STATS_WHY, "LOC_STATS_WHY", L"This session · why blocked",
             L"本次运行 · 拦截原因"},
            {LOC_STATS_TYPE_BOUNCE, "LOC_STATS_TYPE_BOUNCE", L"Accidental double-click", L"误双击"},
            {LOC_STATS_TYPE_BOUNCE_DESC, "LOC_STATS_TYPE_BOUNCE_DESC", L"One click reported as two",
             L"一次点击被识别成两次"},
            {LOC_STATS_TYPE_DRAG, "LOC_STATS_TYPE_DRAG", L"Drag/long-press protection",
             L"拖拽/长按保护"},
            {LOC_STATS_TYPE_DRAG_DESC, "LOC_STATS_TYPE_DRAG_DESC",
             L"A held press or drag delays the release",
             L"长按或拖动会延迟松手"},
            {LOC_STATS_TYPE_WHEEL, "LOC_STATS_TYPE_WHEEL", L"Wheel reversal", L"滚轮反向"},
            {LOC_STATS_TYPE_WHEEL_DESC, "LOC_STATS_TYPE_WHEEL_DESC",
             L"A reversed wheel step was corrected", L"滚轮反向一格，已被自动修正"},
            {LOC_STATS_KEYS, "LOC_STATS_KEYS", L"This session · buttons and wheel",
             L"本次运行 · 按键与滚轮"},
            {LOC_STATS_RESET, "LOC_STATS_RESET", L"Reset session stats", L"重置本次统计"},
            {LOC_STATS_RESET_NOTE, "LOC_STATS_RESET_NOTE", L"Cumulative total is kept", L"累计数字不受影响"},
            {LOC_STATS_EMPTY, "LOC_STATS_EMPTY", L"No data yet", L"暂无数据"},
            {LOC_TRIAL_DAY_LEFT_ONE, "LOC_TRIAL_DAY_LEFT_ONE", L"Trial: 1 day left · Buy full version",
             L"试用还剩 1 天 · 购买完整版"},
        };

        for (int lang = 0; lang < 2; lang++)
        {
            loc_set_language(lang);
            for (int i = 0; i < (int)(sizeof(expected) / sizeof(expected[0])); i++)
            {
                const wchar_t *want = lang == 0 ? expected[i].en : expected[i].zh;
                char msg[96];
                snprintf(msg, ARRAYSIZE(msg), "%s %s", expected[i].name, lang == 0 ? "EN" : "ZH");
                CHECK(wcscmp(loc_str(expected[i].id), want) == 0, msg);
            }
        }
        loc_set_language(-1);
    }

    /* Copy spec §3: every string touched by the copy pass, both languages,
       verbatim. This table is the checklist for the pass (units and spacing,
       sentence-case commands, stats vocabulary, trial/error copy). */
    TEST("Copy spec §3 strings match verbatim in both languages");
    {
        static const struct
        {
            LocId id;
            const char *name;
            const wchar_t *en;
            const wchar_t *zh;
        } expected[] = {
            /* §3.1 units, presets, thresholds */
            {LOC_LEFT_FMT, "LOC_LEFT_FMT", L"Left (%d ms)", L"左键（%d 毫秒）"},
            {LOC_RIGHT_FMT, "LOC_RIGHT_FMT", L"Right (%d ms)", L"右键（%d 毫秒）"},
            {LOC_MIDDLE_FMT, "LOC_MIDDLE_FMT", L"Middle (%d ms)", L"中键（%d 毫秒）"},
            {LOC_X1_FMT, "LOC_X1_FMT", L"Side 1 (%d ms)", L"侧键 1（%d 毫秒）"},
            {LOC_X2_FMT, "LOC_X2_FMT", L"Side 2 (%d ms)", L"侧键 2（%d 毫秒）"},
            {LOC_WHEEL_FMT, "LOC_WHEEL_FMT", L"Wheel (%d ms)", L"滚轮（%d 毫秒）"},
            {LOC_PRESET_DEFAULT, "LOC_PRESET_DEFAULT", L"Default (50 ms)", L"默认（50 毫秒）"},
            {LOC_PRESET_OFFICE, "LOC_PRESET_OFFICE", L"Office mode (60 ms)", L"办公模式（60 毫秒）"},
            {LOC_PRESET_STRICT, "LOC_PRESET_STRICT", L"Strict mode (40 ms)", L"严格模式（40 毫秒）"},
            {LOC_ENTER_THRESHOLD_FMT, "LOC_ENTER_THRESHOLD_FMT",
             L"Enter threshold for %s (%d–%d ms):", L"输入%s的阈值（%d–%d 毫秒）："},
            {LOC_INVALID_THRESHOLD, "LOC_INVALID_THRESHOLD",
             L"Threshold must be between %d and %d ms.", L"阈值需要在 %d 到 %d 毫秒之间。"},
            {LOC_THRESHOLD_VALUE_FMT, "LOC_THRESHOLD_VALUE_FMT", L"%d ms", L"%d 毫秒"},
            /* §3.2 sentence-case commands */
            {LOC_DISABLE_ALL, "LOC_DISABLE_ALL", L"Disable all", L"全部停用"},
            {LOC_ENABLE_ALL, "LOC_ENABLE_ALL", L"Enable all", L"全部启用"},
            {LOC_SMART_DRAG, "LOC_SMART_DRAG", L"Smart Drag protection", L"拖拽/长按保护"},
            {LOC_RESET_STATS, "LOC_RESET_STATS", L"Reset session stats", L"重置本次统计"},
            {LOC_SET_THRESHOLD, "LOC_SET_THRESHOLD", L"Set threshold", L"设置阈值"},
            {LOC_ABOUT_OPEN_STORE, "LOC_ABOUT_OPEN_STORE", L"Buy in store", L"前往购买"},
            {LOC_ABOUT_COPY_DIAG, "LOC_ABOUT_COPY_DIAG", L"Copy diagnostics", L"复制诊断信息"},
            {LOC_ABOUT_EMAIL_FEEDBACK, "LOC_ABOUT_EMAIL_FEEDBACK", L"Email feedback", L"邮件反馈"},
            /* §3.3 statistics */
            {LOC_STATS_MENU_FMT, "LOC_STATS_MENU_FMT", L"Cumulative blocked: %s…",
             L"累计拦截 %s 次…"},
            {LOC_STATS_TITLE, "LOC_STATS_TITLE", L"Blocking statistics", L"拦截统计"},
            {LOC_STATS_SESSION_LABEL, "LOC_STATS_SESSION_LABEL", L"Blocked this session",
             L"本次运行被拦截的事件"},
            {LOC_STATS_CUMULATIVE_FMT, "LOC_STATS_CUMULATIVE_FMT", L"Cumulative blocked: %s",
             L"累计拦截 %s 次"},
            {LOC_STATS_WHY, "LOC_STATS_WHY", L"This session · why blocked",
             L"本次运行 · 拦截原因"},
            {LOC_STATS_TYPE_BOUNCE, "LOC_STATS_TYPE_BOUNCE", L"Accidental double-click", L"误双击"},
            {LOC_STATS_TYPE_BOUNCE_DESC, "LOC_STATS_TYPE_BOUNCE_DESC", L"One click reported as two",
             L"一次点击被识别成两次"},
            {LOC_STATS_TYPE_DRAG, "LOC_STATS_TYPE_DRAG", L"Drag/long-press protection",
             L"拖拽/长按保护"},
            {LOC_STATS_TYPE_DRAG_DESC, "LOC_STATS_TYPE_DRAG_DESC",
             L"A held press or drag delays the release", L"长按或拖动会延迟松手"},
            {LOC_STATS_TYPE_WHEEL, "LOC_STATS_TYPE_WHEEL", L"Wheel reversal", L"滚轮反向"},
            {LOC_STATS_TYPE_WHEEL_DESC, "LOC_STATS_TYPE_WHEEL_DESC",
             L"A reversed wheel step was corrected", L"滚轮反向一格，已被自动修正"},
            {LOC_STATS_KEYS, "LOC_STATS_KEYS", L"This session · buttons and wheel",
             L"本次运行 · 按键与滚轮"},
            {LOC_STATS_RESET, "LOC_STATS_RESET", L"Reset session stats", L"重置本次统计"},
            {LOC_STATS_RESET_NOTE, "LOC_STATS_RESET_NOTE", L"Cumulative total is kept",
             L"累计数字不受影响"},
            {LOC_STATS_EMPTY, "LOC_STATS_EMPTY", L"No data yet", L"暂无数据"},
            /* §3.4 trial, tooltip, errors and old copy */
            {LOC_TRIAL_ENDS_TODAY, "LOC_TRIAL_ENDS_TODAY",
             L"Trial ends today · Buy full version", L"试用今天结束 · 购买完整版"},
            {LOC_TRIAL_DAYS_LEFT, "LOC_TRIAL_DAYS_LEFT",
             L"Trial: %d days left · Buy full version", L"试用还剩 %d 天 · 购买完整版"},
            {LOC_TRIAL_DAY_LEFT_ONE, "LOC_TRIAL_DAY_LEFT_ONE",
             L"Trial: 1 day left · Buy full version", L"试用还剩 1 天 · 购买完整版"},
            {LOC_TOOLTIP, "LOC_TOOLTIP", L"MouseFix — click to configure",
             L"MouseFix — 点一下查看设置"},
            {LOC_FILTERING_PAUSED, "LOC_FILTERING_PAUSED",
             L"Filtering paused — trial ended", L"试用已过期，过滤已暂停"},
            {LOC_TOOLTIP_TRIAL_ENDED, "LOC_TOOLTIP_TRIAL_ENDED",
             L"MouseFix — trial ended, click to buy", L"MouseFix — 试用已结束，点击购买"},
            {LOC_ALREADY_RUNNING_TEXT, "LOC_ALREADY_RUNNING_TEXT",
             L"MouseFix is already running. Click the tray icon to open its menu.",
             L"MouseFix 已经在运行，点一下托盘图标打开菜单。"},
            {LOC_LINK_OPEN_FAILED, "LOC_LINK_OPEN_FAILED", L"Could not open the link.",
             L"无法打开链接。"},
            {LOC_SETTINGS_SAVE_FAILED, "LOC_SETTINGS_SAVE_FAILED",
             L"Couldn't save your settings. Your change works for now, but it may be lost "
             L"when you restart MouseFix. Error code: %lu",
             L"设置未能保存。本次调整现在生效，但重启 MouseFix 后可能丢失。错误码：%lu"},
            {LOC_SETTINGS_READ_FAILED_TITLE, "LOC_SETTINGS_READ_FAILED_TITLE",
             L"Some settings couldn't be read", L"部分设置无法读取"},
            {LOC_TRIAL_EXPIRED_TEXT, "LOC_TRIAL_EXPIRED_TEXT",
             L"Your trial has ended. Buy in the Microsoft Store, then restart MouseFix to "
             L"resume filtering.",
             L"试用已结束。在 Microsoft Store 购买后，重启 MouseFix 即可恢复过滤。"},
            {LOC_REVIEW_TEXT, "LOC_REVIEW_TEXT",
             L"If it has caught the accidental double-clicks, would you leave a Store review?",
             L"如果它帮你拦截了误双击，愿意在商店留个评价吗？"},
            {LOC_ERROR_TITLE, "LOC_ERROR_TITLE", L"Error", L"错误"},
            {LOC_ERR_LOGGER_INIT, "LOC_ERR_LOGGER_INIT", L"Failed to initialize logger",
             L"日志记录器初始化失败"},
        };

        for (int lang = 0; lang < 2; lang++)
        {
            loc_set_language(lang);
            for (int i = 0; i < (int)(sizeof(expected) / sizeof(expected[0])); i++)
            {
                const wchar_t *want = lang == 0 ? expected[i].en : expected[i].zh;
                char msg[96];
                snprintf(msg, ARRAYSIZE(msg), "%s %s", expected[i].name, lang == 0 ? "EN" : "ZH");
                CHECK(wcscmp(loc_str(expected[i].id), want) == 0, msg);
            }
        }
        loc_set_language(-1);
    }

    /* Copy spec §3/§6: every LocId exists in both languages, never uses an
       ASCII "..." where the UI convention is the U+2026 ellipsis, and consumes
       the same printf arguments in the same order in both languages. The
       per-id CHECKs name the table slot so a failure points at the id without
       printing the whole table. */
    TEST("Every localized string is non-empty and keeps the same format arguments");
    {
        wchar_t en_sig[64];
        wchar_t zh_sig[64];

        for (int id = 0; id < LOC_COUNT; id++)
        {
            const wchar_t *en;
            const wchar_t *zh;
            char msg[96];

            loc_set_language(0);
            en = loc_str((LocId)id);
            loc_set_language(1);
            zh = loc_str((LocId)id);

            snprintf(msg, ARRAYSIZE(msg), "id %d (EN) is non-empty and has no ASCII ellipsis", id);
            CHECK(en[0] != L'\0' && wcsstr(en, L"...") == NULL, msg);
            snprintf(msg, ARRAYSIZE(msg), "id %d (ZH) is non-empty and has no ASCII ellipsis", id);
            CHECK(zh[0] != L'\0' && wcsstr(zh, L"...") == NULL, msg);

            format_specifier_signature(en, en_sig, ARRAYSIZE(en_sig));
            format_specifier_signature(zh, zh_sig, ARRAYSIZE(zh_sig));
            snprintf(msg, ARRAYSIZE(msg), "id %d has the same EN/ZH format signature", id);
            CHECK(wcscmp(en_sig, zh_sig) == 0, msg);
        }

        /* Prove the parser itself: an all-empty signature would make the loop
           above pass vacuously, and a swapped type order must be detected. */
        format_specifier_signature(L"Left (%d ms)", en_sig, ARRAYSIZE(en_sig));
        CHECK(wcscmp(en_sig, L"d|") == 0, "the format parser extracts the conversion type");
        format_specifier_signature(L"输入%s的阈值（%d–%d 毫秒）：", zh_sig, ARRAYSIZE(zh_sig));
        CHECK(wcscmp(zh_sig, L"s|d|d|") == 0, "the format parser keeps type order and count");
        format_specifier_signature(L"%s %d", en_sig, ARRAYSIZE(en_sig));
        format_specifier_signature(L"%d %s", zh_sig, ARRAYSIZE(zh_sig));
        CHECK(wcscmp(en_sig, zh_sig) != 0, "a swapped type order changes the signature");
        loc_set_language(-1);
    }

    /* Copy spec §8: the copyright line names CodingTech and the shared support
       email. The address is pinned separately so a drifted contact_info.h
       cannot make the copyright and the mailto: URL agree on the wrong value. */
    TEST("About copyright shows CodingTech and the support email in both languages");
    {
        CHECK(wcscmp(MOUSEFIX_SUPPORT_EMAIL, L"matreshka999@icloud.com") == 0,
              "the shared support email constant pins the address");
        loc_set_language(0);
        CHECK(wcscmp(loc_str(LOC_ABOUT_COPYRIGHT),
                     L"© 2026 CodingTech · " MOUSEFIX_SUPPORT_EMAIL) == 0,
              "EN copyright");
        loc_set_language(1);
        CHECK(wcscmp(loc_str(LOC_ABOUT_COPYRIGHT),
                     L"© 2026 CodingTech · " MOUSEFIX_SUPPORT_EMAIL) == 0,
              "ZH copyright");
        loc_set_language(-1);
    }

    /* loc_button_name() labels the per-button threshold prompt in main.c and
       the diagnostics button list in ui_format.c; the About buttons get their
       labels from loc_str(LOC_ABOUT_*), not from here. -1 and
       MOUSE_BUTTON_COUNT are the two out-of-range ends; both fall back to
       Left, and a normal index still maps to its own label. */
    TEST("loc_button_name falls back to Left for out-of-range indexes");
    {
        loc_set_language(0);
        CHECK(wcscmp(loc_button_name(-1), loc_str(LOC_BTN_LEFT)) == 0,
              "-1 falls back to Left");
        CHECK(wcscmp(loc_button_name(MOUSE_BUTTON_COUNT), loc_str(LOC_BTN_LEFT)) == 0,
              "MOUSE_BUTTON_COUNT falls back to Left");
        CHECK(wcscmp(loc_button_name(1), loc_str(LOC_BTN_RIGHT)) == 0,
              "a valid index still maps to its own label");
        loc_set_language(-1);
    }

    /* Spec §10/§11: the singular/plural choice lives in the localization layer.
       Only English needs a distinct singular string; Chinese reuses one text for
       both counts. The context-menu formatter must delegate, not re-implement. */
    TEST("Trial day text picks singular or plural in the localization layer");
    {
        wchar_t buf[64];
        loc_set_language(0);
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 1), "EN one day formats");
        CHECK(wcscmp(buf, L"Trial: 1 day left · Buy full version") == 0, "EN one day is singular");
        CHECK(wcsstr(buf, L"1 days") == NULL, "EN one day never says 1 days");
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 7), "EN seven days formats");
        CHECK(wcscmp(buf, L"Trial: 7 days left · Buy full version") == 0, "EN seven days is plural");
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 1) &&
                  wcscmp(buf, L"Trial: 1 day left · Buy full version") == 0,
              "the context-menu wrapper delegates the singular choice");
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 7) &&
                  wcscmp(buf, L"Trial: 7 days left · Buy full version") == 0,
              "the context-menu wrapper delegates the plural choice");

        loc_set_language(1);
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 1) &&
                  wcscmp(buf, L"试用还剩 1 天 · 购买完整版") == 0,
              "ZH one day");
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 7) &&
                  wcscmp(buf, L"试用还剩 7 天 · 购买完整版") == 0,
              "ZH seven days");
        CHECK(wcsstr(buf, L"购买完整版") != NULL, "ZH keeps the call to action");
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 1) &&
                  wcscmp(buf, L"试用还剩 1 天 · 购买完整版") == 0,
              "ZH wrapper one day");
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 7) &&
                  wcscmp(buf, L"试用还剩 7 天 · 购买完整版") == 0,
              "ZH wrapper seven days");

        CHECK(!loc_format_trial_text(NULL, ARRAYSIZE(buf), 7), "NULL buffer reports failure");
        CHECK(!loc_format_trial_text(buf, 0, 7), "zero capacity reports failure");
        loc_set_language(-1);
    }

    /* Copy spec §3.4/§4: a non-positive remainder renders the "ends today"
       copy, which has no %d, so the formatter must take the no-vararg path
       instead of printing a negative or zero count. */
    TEST("Trial label treats zero and negative days as ends today");
    {
        wchar_t buf[64];
        loc_set_language(0);
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 0) &&
                  wcscmp(buf, L"Trial ends today · Buy full version") == 0,
              "EN zero days is ends today");
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), -1) &&
                  wcscmp(buf, L"Trial ends today · Buy full version") == 0,
              "EN negative days is ends today");
        CHECK(context_menu_format_trial_text(buf, ARRAYSIZE(buf), 0) &&
                  wcscmp(buf, L"Trial ends today · Buy full version") == 0,
              "the context-menu wrapper delegates the zero-day copy");
        loc_set_language(1);
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), 0) &&
                  wcscmp(buf, L"试用今天结束 · 购买完整版") == 0,
              "ZH zero days is ends today");
        CHECK(loc_format_trial_text(buf, ARRAYSIZE(buf), -1) &&
                  wcscmp(buf, L"试用今天结束 · 购买完整版") == 0,
              "ZH negative days is ends today");
        {
            wchar_t tiny[8];
            CHECK(!loc_format_trial_text(tiny, ARRAYSIZE(tiny), 0),
                  "the no-arg ends-today copy still reports a buffer too small");
        }
        loc_set_language(-1);
    }

    /* A source/portable run has no MSIX StartupTask, so the packaged first-run
       copy ("it starts with Windows") is untrue; use the startup-folder copy. */
    TEST("First-run hint tells portable users how to start at login");
    {
        loc_set_language(0);
        CHECK(wcsstr(loc_str(LOC_FIRST_RUN_TEXT_PORTABLE), L"startup folder") != NULL,
              "portable copy names the startup folder");
        CHECK(wcscmp(loc_str(LOC_FIRST_RUN_TEXT_PORTABLE), loc_str(LOC_FIRST_RUN_TEXT)) != 0,
              "portable copy differs from the packaged copy");
        loc_set_language(-1);
    }

    TEST("ui_format_count groups thousands by locale");
    {
        wchar_t buf[32];
        CHECK(ui_format_count(buf, ARRAYSIZE(buf), 0, L"en-US"), "0 fits");
        CHECK(wcscmp(buf, L"0") == 0, "zero");
        CHECK(ui_format_count(buf, ARRAYSIZE(buf), 1000, L"en-US") && wcscmp(buf, L"1,000") == 0, "1000");
        CHECK(ui_format_count(buf, ARRAYSIZE(buf), 1234567, L"en-US") && wcscmp(buf, L"1,234,567") == 0, "1234567");
        CHECK(ui_format_count(buf, ARRAYSIZE(buf), 1234, LOCALE_NAME_INVARIANT) && wcscmp(buf, L"1,234") == 0,
              "invariant groups the same way");
        /* Non-comma grouping locale: de-DE is NLS-available on this host and
           groups with dots, so this proves the separators come from the locale
           data instead of a hard-coded comma. */
        CHECK(ui_format_count(buf, ARRAYSIZE(buf), 1234567, L"de-DE") &&
              wcscmp(buf, L"1.234.567") == 0,
              "de-DE groups 1234567 as 1.234.567");
        CHECK(wcscmp(buf, L"1,234,567") != 0, "de-DE output is not the en-US comma form");
        /* D3 bounds the percent claim: the helper appends the locale
           percent symbol with no spacing, which matches the zh/en UI
           convention only. Other locales' placement (for example de-DE
           writes "65 %") is not promised, so no de-DE percent
           assertion pins that assumption. */
        CHECK(!ui_format_count(buf, 4, 1234, L"en-US"), "too small buffer fails");
        CHECK(buf[0] == L'\0', "a failed count leaves an empty string");

        CHECK(ui_format_percent(buf, ARRAYSIZE(buf), 65, L"en-US") && wcscmp(buf, L"65%") == 0, "percent");
        CHECK(ui_format_percent(buf, ARRAYSIZE(buf), 0, LOCALE_NAME_INVARIANT) && wcscmp(buf, L"0%") == 0,
              "zero percent");
        {
            wchar_t tiny[2];
            CHECK(!ui_format_percent(tiny, ARRAYSIZE(tiny), 65, L"en-US"), "percent needs room for its symbol");
            CHECK(tiny[0] == L'\0', "a failed percent leaves an empty string");
        }
    }

    /* D11: the About feedback button opens the system mail composer. The
       helper is pure, so the exact URL and every failure mode are pinned. */
    TEST("ui_format_support_mail_url builds the feedback mail link");
    {
        wchar_t buf[160];
        CHECK(wcscmp(MOUSEFIX_SUPPORT_EMAIL, L"matreshka999@icloud.com") == 0,
              "the shared support email constant pins the address");
        CHECK(ui_format_support_mail_url(buf, ARRAYSIZE(buf), L"1.0.15") &&
                  wcscmp(buf, L"mailto:" MOUSEFIX_SUPPORT_EMAIL
                              L"?subject=MouseFix%201.0.15%20feedback") == 0,
              "the version and fixed spaces are percent-encoded");
        CHECK(ui_format_support_mail_url(buf, ARRAYSIZE(buf), NULL) &&
                  wcscmp(buf, L"mailto:" MOUSEFIX_SUPPORT_EMAIL
                              L"?subject=MouseFix%20feedback") == 0,
              "a NULL version omits the version token");
        CHECK(ui_format_support_mail_url(buf, ARRAYSIZE(buf), L"") &&
                  wcscmp(buf, L"mailto:" MOUSEFIX_SUPPORT_EMAIL
                              L"?subject=MouseFix%20feedback") == 0,
              "an empty version omits the version token");
        CHECK(!ui_format_support_mail_url(NULL, ARRAYSIZE(buf), L"1.0.15"),
              "NULL out reports failure");
        CHECK(!ui_format_support_mail_url(buf, 0, L"1.0.15"),
              "zero capacity reports failure");
        {
            wchar_t tiny[8];
            wmemset(tiny, L'x', ARRAYSIZE(tiny));
            CHECK(!ui_format_support_mail_url(tiny, ARRAYSIZE(tiny), L"1.0.15"),
                  "a buffer too small reports failure");
            CHECK(tiny[0] == L'\0', "a failed mail URL leaves an empty string");
        }
    }

    TEST("ui_compute_shares uses the largest remainder");
    {
        uint32_t shares[3];
        uint32_t parts[3] = {800, 300, 134};
        ui_compute_shares(parts, 3, shares);
        CHECK(shares[0] == 65 && shares[1] == 24 && shares[2] == 11, "largest remainder");

        uint32_t tie[3] = {1, 1, 1};
        ui_compute_shares(tie, 3, shares);
        CHECK(shares[0] == 34 && shares[1] == 33 && shares[2] == 33, "tie -> lower index first");

        uint32_t single[3] = {1, 0, 0};
        ui_compute_shares(single, 3, shares);
        CHECK(shares[0] == 100 && shares[1] == 0 && shares[2] == 0, "a single part takes all 100");

        uint32_t fractional[3] = {1, 2, 3};
        ui_compute_shares(fractional, 3, shares);
        CHECK(shares[0] == 17 && shares[1] == 33 && shares[2] == 50,
              "the leftover point goes to the largest fraction");
        CHECK(shares[0] + shares[1] + shares[2] == 100, "shares sum to 100");

        uint32_t zero[3] = {0, 0, 0};
        ui_compute_shares(zero, 3, shares);
        CHECK(shares[0] == 0 && shares[1] == 0 && shares[2] == 0, "empty total -> zeros");
    }

    TEST("ui_format_button_source orders by count and skips zeros");
    {
        wchar_t buf[192];
        uint32_t counts[MOUSE_BUTTON_COUNT] = {800, 40, 2, 5, 1, 386};

        loc_set_language(0);
        CHECK(ui_format_button_source(buf, ARRAYSIZE(buf), counts, L"en-US"), "EN button source fits");
        CHECK(wcscmp(buf, L"Left 800 · Wheel 386 · Right 40 · Side 1 5 · Middle 2 · Side 2 1") == 0,
              "EN order: count desc, index asc, zero skipped");

        loc_set_language(1);
        CHECK(ui_format_button_source(buf, ARRAYSIZE(buf), counts, L"en-US"), "ZH button source fits");
        CHECK(wcscmp(buf, L"左键 800 · 滚轮 386 · 右键 40 · 侧键 1 5 · 中键 2 · 侧键 2 1") == 0,
              "ZH button names and order");
        loc_set_language(0);

        uint32_t tied[MOUSE_BUTTON_COUNT] = {5, 5, 0, 0, 0, 0};
        CHECK(ui_format_button_source(buf, ARRAYSIZE(buf), tied, L"en-US") && wcscmp(buf, L"Left 5 · Right 5") == 0,
              "equal counts keep the button index order");

        uint32_t grouped[MOUSE_BUTTON_COUNT] = {1234567, 0, 0, 0, 0, 0};
        CHECK(ui_format_button_source(buf, ARRAYSIZE(buf), grouped, L"en-US") && wcscmp(buf, L"Left 1,234,567") == 0,
              "counts use the same locale grouping");

        uint32_t empty[MOUSE_BUTTON_COUNT] = {0, 0, 0, 0, 0, 0};
        CHECK(!ui_format_button_source(buf, ARRAYSIZE(buf), empty, L"en-US"), "all zero -> false");
        CHECK(buf[0] == L'\0', "all zero -> empty string");

        uint32_t only_right[MOUSE_BUTTON_COUNT] = {0, 7, 0, 0, 0, 0};
        CHECK(ui_format_button_source(buf, ARRAYSIZE(buf), only_right, L"en-US") && wcscmp(buf, L"Right 7") == 0,
              "a single non-zero button has no separator");

        {
            wchar_t tiny[8];
            CHECK(!ui_format_button_source(tiny, ARRAYSIZE(tiny), counts, L"en-US"), "too small buffer fails");
            CHECK(tiny[0] == L'\0', "a failed button source leaves an empty string");
        }
        loc_set_language(-1);
    }

    TEST("ui_format_version_line formats through the caller-localized format");
    {
        wchar_t buf[64];
        CHECK(ui_format_version_line(buf, ARRAYSIZE(buf), L"Version %s · %s", L"1.0.15", L"Microsoft Store") &&
              wcscmp(buf, L"Version 1.0.15 · Microsoft Store") == 0, "EN version line");
        CHECK(ui_format_version_line(buf, ARRAYSIZE(buf), L"版本 %s · %s", L"1.0.15", L"Microsoft Store 版") &&
              wcscmp(buf, L"版本 1.0.15 · Microsoft Store 版") == 0, "ZH version line");
        {
            wchar_t tiny[8];
            CHECK(!ui_format_version_line(tiny, ARRAYSIZE(tiny), L"Version %s · %s", L"1.0.15", L"Microsoft Store"),
                  "too small buffer fails");
            CHECK(tiny[0] == L'\0', "a failed version line leaves an empty string");
        }
    }

    TEST("ui_format_diagnostics matches the fixed support format");
    {
        UiDiagnostics diag;
        memset(&diag, 0, sizeof(diag));
        diag.version = L"1.0.15";
        diag.channel = L"Microsoft Store";
        diag.arch = L"x64";
        diag.windows_version = L"10.0.22631";
        diag.preset = L"Default (50ms)";
        diag.license = L"Full";
        diag.filtering_enabled = true;
        diag.session_total = 1234;
        diag.cumulative_total = 12345;
        diag.type_counts[0] = 800;
        diag.type_counts[1] = 300;
        diag.type_counts[2] = 134;
        diag.button_counts[MOUSE_BUTTON_LEFT] = 800;
        diag.button_counts[MOUSE_BUTTON_RIGHT] = 40;
        diag.button_counts[MOUSE_BUTTON_MIDDLE] = 2;
        diag.button_counts[MOUSE_BUTTON_X1] = 5;
        diag.button_counts[MOUSE_BUTTON_X2] = 1;
        diag.button_counts[MOUSE_BUTTON_WHEEL] = 386;

        wchar_t buf[1024];
        CHECK(ui_format_diagnostics(buf, ARRAYSIZE(buf), &diag), "diagnostics fit");
        CHECK(wcscmp(buf,
                     L"MouseFix 1.0.15\r\n"
                     L"Channel: Microsoft Store\r\n"
                     L"Arch: x64\r\n"
                     L"Windows: 10.0.22631\r\n"
                     L"Filtering: on\r\n"
                     L"Preset: Default (50ms)\r\n"
                     L"Session blocked: 1,234\r\n"
                     L"Cumulative blocked: 12,345\r\n"
                     L"By type: bounce 800, drag 300, wheel 134\r\n"
                     L"By button: Left 800, Wheel 386, Right 40, Side 1 5, Middle 2, Side 2 1\r\n"
                     L"License: Full") == 0,
              "diagnostics text matches Spec section 7 line for line");

        diag.filtering_enabled = false;
        diag.cumulative_total = 1234567;
        CHECK(ui_format_diagnostics(buf, ARRAYSIZE(buf), &diag), "diagnostics fit with filtering off");
        CHECK(wcsstr(buf, L"Filtering: off\r\n") != NULL, "filtering off is spelled out");
        CHECK(wcsstr(buf, L"Cumulative blocked: 1,234,567\r\n") != NULL, "cumulative uses invariant grouping");

        {
            wchar_t tiny[48];
            CHECK(!ui_format_diagnostics(tiny, ARRAYSIZE(tiny), &diag), "too small buffer fails");
            CHECK(tiny[0] == L'\0', "a failed diagnostics text leaves an empty string");
        }

        UiDiagnostics empty;
        memset(&empty, 0, sizeof(empty));
        empty.version = L"1.0.15";
        empty.channel = L"Portable";
        empty.arch = L"ARM64";
        empty.windows_version = L"10.0.26100";
        empty.preset = L"Custom";
        empty.license = L"Unknown";
        wchar_t empty_buf[1024];
        CHECK(ui_format_diagnostics(empty_buf, ARRAYSIZE(empty_buf), &empty), "empty snapshot fits");
        CHECK(wcscmp(empty_buf,
                     L"MouseFix 1.0.15\r\n"
                     L"Channel: Portable\r\n"
                     L"Arch: ARM64\r\n"
                     L"Windows: 10.0.26100\r\n"
                     L"Filtering: off\r\n"
                     L"Preset: Custom\r\n"
                     L"Session blocked: 0\r\n"
                     L"Cumulative blocked: 0\r\n"
                     L"By type: bounce 0, drag 0, wheel 0\r\n"
                     L"By button: none\r\n"
                     L"License: Unknown") == 0,
              "empty snapshot lists zeros and no buttons");
    }

    TEST("Filtering controls are only available while the trial is active");
    CHECK(context_menu_filtering_available(STORE_LICENSE_FULL), "full: filtering on");
    CHECK(context_menu_filtering_available(STORE_LICENSE_TRIAL), "trial: filtering on");
    CHECK(context_menu_filtering_available(STORE_LICENSE_UNKNOWN), "unknown: fail-open on");
    CHECK(!context_menu_filtering_available(STORE_LICENSE_EXPIRED), "expired: filtering off");

    TEST("Expired-trial menu commands are identified");
    CHECK(context_menu_is_filtering_command(IDM_TOGGLE_LEFT), "button toggle is a filtering command");
    CHECK(context_menu_is_filtering_command(IDM_THRESHOLD_BASE + 1), "quick threshold is a filtering command");
    CHECK(context_menu_is_filtering_command(IDM_THRESHOLD_CUSTOM_BASE + 0), "custom threshold is a filtering command");
    CHECK(context_menu_is_filtering_command(IDM_PRESET_DEFAULT), "preset is a filtering command");
    CHECK(context_menu_is_filtering_command(IDM_SMART_DRAG_BASE + 0), "smart drag is a filtering command");
    CHECK(!context_menu_is_filtering_command(IDM_EXIT), "exit is not a filtering command");
    CHECK(!context_menu_is_filtering_command(IDM_ABOUT_DIALOG), "about dialog is not a filtering command");
    CHECK(!context_menu_is_filtering_command(IDM_OPEN_STATS), "statistics window is not a filtering command");

    /* Task 7 (Spec §3/§11): the old greyed "Total Blocked" row is gone; the
       first entry is a clickable cumulative count that opens the statistics
       window, and the number is grouped by the user locale with no unit of
       its own appended by C code. */
    TEST("Cumulative menu entry opens the statistics window");
    {
        ContextMenuManager menu = {0};
        StoreLicenseInfo license;
        wchar_t count[64];
        wchar_t expected[128];
        wchar_t actual[128];
        UINT state;

        memset(&license, 0, sizeof(license));
        license.state = STORE_LICENSE_FULL;
        CHECK(context_menu_create(&menu, &manager, &license, 1234), "menu created");
        if (menu.menu)
        {
            state = GetMenuState(menu.menu, 0, MF_BYPOSITION);
            CHECK(((state & MF_GRAYED) == 0) && ((state & MF_SEPARATOR) == 0),
                  "the cumulative entry is a clickable string row");
            CHECK(GetMenuItemID(menu.menu, 0) == IDM_OPEN_STATS,
                  "the first row is IDM_OPEN_STATS");
            ui_format_count(count, ARRAYSIZE(count), 1234, NULL);
            StringCchPrintfW(expected, ARRAYSIZE(expected), loc_str(LOC_STATS_MENU_FMT), count);
            actual[0] = L'\0';
            GetMenuStringW(menu.menu, 0, actual, (int)ARRAYSIZE(actual), MF_BYPOSITION);
            CHECK(wcscmp(actual, expected) == 0,
                  "the entry text is the localized cumulative format with a grouped count");
            context_menu_destroy(&menu);
        }
    }

    TEST("Quick threshold menu derives from the preset table");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_LEFT, 0) == 40, "left strict");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_LEFT, 1) == 50, "left default");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_LEFT, 2) == 60, "left office");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_WHEEL, 0) == 20, "wheel strict");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_WHEEL, 1) == 30, "wheel default");
    CHECK(context_menu_threshold_value(MOUSE_BUTTON_WHEEL, 2) == 35, "wheel office");

    /* Test 18: Review trigger - block count threshold. */
    TEST("Review trigger: 199 blocks no, 200 blocks yes");
    {
        ReviewDecisionInput in = {0};
        in.cumulative_blocks = 199;
        CHECK(!review_should_prompt(&in), "199 blocks does not prompt");
        in.cumulative_blocks = 200;
        CHECK(review_should_prompt(&in), "200 blocks prompts");
    }

    TEST("Review prompt does not default to opening the Store");
    CHECK(review_prompt_default_button() == 2, "No thanks is the default button");
    CHECK(review_prompt_default_button() != 1, "Rate now is not the default");
    CHECK(review_prompt_allows_escape(), "Esc can dismiss the prompt");

    /* Test 19: Review trigger - already prompted never fires again. */
    TEST("Review trigger: already prompted is silent");
    {
        ReviewDecisionInput in = {0};
        in.cumulative_blocks = 500;
        in.already_prompted = true;
        CHECK(!review_should_prompt(&in), "Already prompted does not prompt again");
    }

    TEST("Review trigger: time alone is not value");
    {
        ReviewDecisionInput in = {0};
        in.cumulative_blocks = 0;
        CHECK(!review_should_prompt(&in), "zero blocks stays quiet");
    }

    /* The prompt must wait for an idle moment: only then is the one prompt
       not wasted on a menu, a dialog or a held button. */
    TEST("Review gate waits for an idle moment");
    {
        ReviewDecisionInput in = {0};
        in.cumulative_blocks = REVIEW_BLOCK_THRESHOLD;
        CHECK(review_gate_can_show(&in), "idle with enough blocks can show");
        in.modal_open = true;
        CHECK(!review_gate_can_show(&in), "open menu or dialog blocks");
        in.modal_open = false; in.any_button_down = true;
        CHECK(!review_gate_can_show(&in), "held button blocks");
        in.any_button_down = false; in.any_pending_release = true;
        CHECK(!review_gate_can_show(&in), "held release blocks");
        in.any_pending_release = false; in.license_pending = true;
        CHECK(!review_gate_can_show(&in), "license query blocks");
        in.license_pending = false; in.expired = true;
        CHECK(!review_gate_can_show(&in), "expired trial blocks");
        in.expired = false; in.already_prompted = true;
        CHECK(!review_gate_can_show(&in), "already prompted stays quiet");
        in.already_prompted = false; in.cumulative_blocks = REVIEW_BLOCK_THRESHOLD - 1;
        CHECK(!review_gate_can_show(&in), "below the threshold stays quiet");
    }

    /* Test 22: Precision touchpad duplicate down, Smart Drag off.
       The duplicate is swallowed, but the real release must still go out. */
    TEST("Touchpad duplicate down: duplicate swallowed, release passes");
    debounce_reset_statistics(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 1, 1, 200);

    MouseEvent down22 = {0};
    down22.button = MOUSE_BUTTON_LEFT;
    down22.timestamp = 20000000;
    down22.is_down = true;
    down22.x = 100;
    down22.y = 100;
    CHECK(!debounce_process_event(&manager, &down22), "First DOWN passes");

    MouseEvent dup22 = down22;
    dup22.timestamp += 200;  /* 200us later, inside the 1ms window */
    CHECK(debounce_process_event(&manager, &dup22), "Duplicate DOWN swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
          "Still PRESSED after duplicate");
    CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1,
          "Duplicate counted once");

    MouseEvent up22 = down22;
    up22.is_down = false;
    up22.timestamp = 20050000;
    CHECK(!debounce_process_event(&manager, &up22), "Release passes");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "Back to IDLE");

    /* Test 23: The same duplicate with Smart Drag on must not lose the press
       time; the eventual release still enters the confirm window. */
    TEST("Touchpad duplicate down: Smart Drag still sees the original press");
    debounce_reset_statistics(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);

    MouseEvent down23 = {0};
    down23.button = MOUSE_BUTTON_LEFT;
    down23.timestamp = 21000000;
    down23.is_down = true;
    down23.x = 100;
    down23.y = 100;
    CHECK(!debounce_process_event(&manager, &down23), "First DOWN passes");

    MouseEvent dup23 = down23;
    dup23.timestamp += 200;
    CHECK(debounce_process_event(&manager, &dup23), "Duplicate DOWN swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == down23.timestamp,
          "downTime preserved");

    MouseEvent up23 = down23;
    up23.is_down = false;
    up23.timestamp = down23.timestamp + 300000;  /* 300ms hold */
    CHECK(debounce_process_event(&manager, &up23), "Release held by Smart Drag");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
          "State is CONFIRMING");
    CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag,
          "Slow click, not a drag");
    debounce_reset_statistics(&manager);

    /* Test 24: Smart Drag is per button; turning it off flushes a held release. */
    TEST("Per-button Smart Drag: right button enable and disable");
    debounce_reset_statistics(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_RIGHT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_RIGHT, 50, 1, 200);

    MouseEvent down24 = {0};
    down24.button = MOUSE_BUTTON_RIGHT;
    down24.timestamp = 22000000;
    down24.is_down = true;
    down24.x = 100;
    down24.y = 100;
    CHECK(!debounce_process_event(&manager, &down24), "Right DOWN passes");

    MouseEvent up24 = down24;
    up24.is_down = false;
    up24.timestamp = down24.timestamp + 300000;
    CHECK(debounce_process_event(&manager, &up24), "Right release held");
    CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_CONFIRMING,
          "Right is CONFIRMING");

    debounce_set_smart_drag(&manager, MOUSE_BUTTON_RIGHT, false);
    CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
          "Disabling Smart Drag clears CONFIRMING");
    CHECK(!debounce_has_pending_releases(&manager), "No pending release");
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_RIGHT, false);

    /* Test 25: The UI snapshot returns all three settings under one lock. */
    TEST("Button config snapshot");
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 33, 1, 200);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);

    DebounceButtonConfig config = debounce_get_button_config(&manager, MOUSE_BUTTON_LEFT);
    CHECK(config.threshold_ms == 33, "Snapshot threshold");
    CHECK(!config.monitored, "Snapshot monitored");
    CHECK(!config.smart_drag_enabled, "Snapshot Smart Drag");

    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);

    /* Test 26: down / duplicate down / up with Smart Drag off. The duplicate
       is swallowed, the press survives and the real up passes. */
    TEST("Duplicate down, Smart Drag off: down passes, dup swallowed, up passes");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 100000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "First DOWN passes");

        MouseEvent dup = down;
        dup.timestamp = t + 200; /* 0.2ms later */
        CHECK(debounce_process_event(&manager, &dup), "Duplicate DOWN blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "State stays PRESSED");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1,
              "Duplicate counted once");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 50000;
        CHECK(!debounce_process_event(&manager, &up), "Real UP passes");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE after UP");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1,
              "UP adds no block");
    }

    /* Test 27: the same sequence with Smart Drag on. A short press stays a
       click; the duplicate must not turn it into a drag. */
    TEST("Duplicate down, Smart Drag on: short click still passes");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 101000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "First DOWN passes");

        MouseEvent dup = down;
        dup.timestamp = t + 200;
        CHECK(debounce_process_event(&manager, &dup), "Duplicate DOWN blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == t,
              "downTime preserved");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 50000; /* 50ms hold, no move */
        CHECK(!debounce_process_event(&manager, &up), "UP passes, not a drag");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE");
    }

    /* Test 28: three downs then one up. Only the first passes, the two
       duplicates are swallowed separately and the up still passes. */
    TEST("down/down/down/up: two duplicates swallowed, up passes");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 102000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "First DOWN passes");

        MouseEvent dup1 = down;
        dup1.timestamp = t + 100;
        MouseEvent dup2 = down;
        dup2.timestamp = t + 200;
        CHECK(debounce_process_event(&manager, &dup1), "Second DOWN blocked");
        CHECK(debounce_process_event(&manager, &dup2), "Third DOWN blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "Still PRESSED");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 2,
              "Each duplicate counted once");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 60000;
        CHECK(!debounce_process_event(&manager, &up), "UP passes");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE");
    }

    /* Test 29: a second up with no press in between must pass through and not
       count as anything. */
    TEST("Repeated UP in IDLE passes through");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 103000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 60000;
        CHECK(!debounce_process_event(&manager, &up), "First UP passes");

        MouseEvent up2 = up;
        up2.timestamp = t + 90000;
        CHECK(!debounce_process_event(&manager, &up2), "Second UP passes");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 0,
              "No block counted");
    }

    /* Test 30: bounce after a completed click. The press and its duplicate
       are one blocked press; the up closes it. */
    TEST("Bounce after up: pair blocked, duplicate not counted twice");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 104000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 60000;
        CHECK(!debounce_process_event(&manager, &up), "Click UP passes");

        MouseEvent bounce = down;
        bounce.timestamp = t + 80000; /* 20ms after the up */
        CHECK(debounce_process_event(&manager, &bounce), "Bounce DOWN blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_BLOCKED,
              "State BLOCKED");

        MouseEvent bounce_dup = down;
        bounce_dup.timestamp = t + 80200;
        CHECK(debounce_process_event(&manager, &bounce_dup),
              "Duplicate bounce DOWN swallowed");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1,
              "Blocked press counted once, not per duplicate");

        MouseEvent bounce_up = down;
        bounce_up.is_down = false;
        bounce_up.timestamp = t + 140000;
        CHECK(debounce_process_event(&manager, &bounce_up), "Bounce UP blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE after the bounce pair");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 1,
              "Total still one block");
    }

    /* Test 31: duplicate down inside CONFIRMING after a real drag. The drag
       continues: no replay is queued and the original press is kept. */
    TEST("CONFIRMING (drag) + duplicate down: drag continues, nothing replayed");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 105000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 100000; /* 100ms, moved 30px */
        up.x = 40;
        CHECK(debounce_process_event(&manager, &up), "Drag UP held");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "State CONFIRMING");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag,
              "releaseWasDrag true");

        clear_queue(&manager);
        MouseEvent dup = down;
        dup.timestamp = t + 130000;
        dup.x = 40;
        dup.y = 40;
        CHECK(debounce_process_event(&manager, &dup),
              "Duplicate DOWN during drag swallowed");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "Back to PRESSED");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == t,
              "Original downTime kept");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downPoint.x == 10 &&
              manager.buttons[MOUSE_BUTTON_LEFT].downPoint.y == 10,
              "Original downPoint kept");
        CHECK(manager.inject_count == 0, "No replay queued for a drag");
    }

    /* Test 32: duplicate down inside CONFIRMING after a slow click. The held
       release is replayed first, then the new press, in one batch. */
    TEST("CONFIRMING (slow click) + duplicate down: release+press replayed");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 106000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000; /* 300ms, no move */
        CHECK(debounce_process_event(&manager, &up), "Slow-click UP held");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "State CONFIRMING");
        CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag,
              "releaseWasDrag false");

        clear_queue(&manager);
        MouseEvent next_down = down;
        next_down.timestamp = t + 330000;
        CHECK(debounce_process_event(&manager, &next_down),
              "Press during the confirm window swallowed");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "State PRESSED for the replayed press");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == t + 330000,
              "downTime reset for the replayed press");
        CHECK(manager.inject_count == 2, "UP and DOWN queued together");
        if (manager.inject_count == 2)
        {
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
                  "First queued event is LEFTUP");
            CHECK(manager.inject_queue[1].input.mi.dwFlags == MOUSEEVENTF_LEFTDOWN,
                  "Second queued event is LEFTDOWN");
            CHECK(manager.inject_queue[0].button == MOUSE_BUTTON_LEFT &&
                  manager.inject_queue[1].button == MOUSE_BUTTON_LEFT,
                  "Both events belong to the left button");
        }

        /* Model a normal run: the worker has already sent the replay by the
           time the next release arrives. */
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].replayInflight,
              "replay marked in flight");
        manager.buttons[MOUSE_BUTTON_LEFT].replayInflight = false;

        MouseEvent final_up = down;
        final_up.is_down = false;
        final_up.timestamp = t + 430000; /* 100ms after the replay press */
        CHECK(!debounce_process_event(&manager, &final_up),
              "Following UP passes");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE");
    }

    /* Test 33: disabling a button inside the confirm window flushes the held
       release instead of stranding it. */
    TEST("set_monitored(false) during CONFIRMING flushes the release");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 107000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        debounce_process_event(&manager, &up);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "Held release pending");

        clear_queue(&manager);
        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, false);
        CHECK(!debounce_get_button_config(&manager, MOUSE_BUTTON_LEFT).monitored,
              "Button disabled");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State cleared");
        CHECK(manager.inject_count == 1, "One release queued");
        if (manager.inject_count == 1)
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
                  "Queued event is LEFTUP");

        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    }

    /* Test 34: turning Smart Drag off inside the confirm window does the same. */
    TEST("set_smart_drag(false) during CONFIRMING flushes the release");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 108000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        debounce_process_event(&manager, &up);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "Held release pending");

        clear_queue(&manager);
        debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
        CHECK(!debounce_get_button_config(&manager, MOUSE_BUTTON_LEFT).smart_drag_enabled,
              "Smart Drag disabled");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State cleared");
        CHECK(manager.inject_count == 1, "One release queued");
        if (manager.inject_count == 1)
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
                  "Queued event is LEFTUP");

        debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    }

    /* Test 35: Reset session stats over several held releases sends one release
       per button, in button order, and clears every counter. */
    TEST("Reset statistics flushes every held release");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
    manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag = true;
    manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
    manager.buttons[MOUSE_BUTTON_RIGHT].releaseWasDrag = false;
    manager.buttons[MOUSE_BUTTON_LEFT].blocks = 5;
    manager.buttons[MOUSE_BUTTON_RIGHT].blocks = 7;

    debounce_reset_statistics(&manager);
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE &&
          manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
          "Both buttons back to IDLE");
    CHECK(debounce_get_total_blocks(&manager) == 0, "Counters cleared");
    CHECK(manager.inject_count == 2, "Two releases queued");
    if (manager.inject_count == 2)
    {
        CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP &&
              manager.inject_queue[1].input.mi.dwFlags == MOUSEEVENTF_RIGHTUP,
              "LEFTUP then RIGHTUP");
    }

    /* Test 36 was removed: debounce_flush_pending_releases duplicated the
       shutdown path and had no production caller. */

    /* Test 37: invalid button ids are rejected by every accessor. */
    TEST("Invalid button ids are ignored");
    {
        DebounceButtonConfig bad = debounce_get_button_config(&manager, (MouseButton)MOUSE_BUTTON_COUNT);
        CHECK(bad.threshold_ms == 0 && !bad.monitored && !bad.smart_drag_enabled,
              "Config for button == COUNT is empty");

        bad = debounce_get_button_config(&manager, MOUSE_BUTTON_UNKNOWN);
        CHECK(bad.threshold_ms == 0 && !bad.monitored && !bad.smart_drag_enabled,
              "Config for UNKNOWN is empty");

        debounce_set_smart_drag(&manager, (MouseButton)99, true);
        debounce_set_smart_drag(&manager, MOUSE_BUTTON_UNKNOWN, true);
        debounce_set_monitored(&manager, (MouseButton)-2, true);
        debounce_set_threshold(&manager, (MouseButton)MOUSE_BUTTON_COUNT, 999, 1, 200);
        CHECK(debounce_get_button_blocks(&manager, (MouseButton)99) == 0,
              "Block count for an invalid button is 0");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) != 999,
              "Invalid writes did not land on a real button");

        /* Out-of-range threshold values are rejected too. */
        uint32_t before = debounce_get_button_config(&manager, MOUSE_BUTTON_LEFT).threshold_ms;
        debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 0, 1, 200);
        debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 201, 1, 200);
        CHECK(debounce_get_button_config(&manager, MOUSE_BUTTON_LEFT).threshold_ms == before,
              "Out-of-range thresholds rejected");
    }

    /* Test 38: Reset session stats during a blocked bounce must keep swallowing
       the pending up, otherwise the target sees a release for a press it was
       never given. */
    TEST("Reset during a blocked press keeps the up swallowed");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, false);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 109000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 60000;
        debounce_process_event(&manager, &up);

        MouseEvent bounce = down;
        bounce.timestamp = t + 80000;
        CHECK(debounce_process_event(&manager, &bounce), "Bounce DOWN blocked");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_BLOCKED,
              "State BLOCKED before reset");

        debounce_reset_statistics(&manager);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_BLOCKED,
              "Reset keeps BLOCKED until the up arrives");
        CHECK(debounce_get_button_blocks(&manager, MOUSE_BUTTON_LEFT) == 0,
              "Counters still cleared");

        MouseEvent bounce_up = down;
        bounce_up.is_down = false;
        bounce_up.timestamp = t + 140000;
        CHECK(debounce_process_event(&manager, &bounce_up),
              "Pending UP still swallowed");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "State IDLE after the up");
    }

    /* Test 39: the deferred-release timer flushes every expired button in one
       batch and leaves one still inside the window alone. */
    TEST("Deferred releases flush several expired buttons in one batch");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        uint64_t now = debounce_get_timestamp(&manager);
        manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = now - 151000;
        manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_RIGHT].confirmStartTime = now - 160000;
        manager.buttons[MOUSE_BUTTON_MIDDLE].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_MIDDLE].confirmStartTime = now;

        debounce_check_deferred_releases(&manager);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING &&
              manager.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "Expired left release queued, still CONFIRMING");
        CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_CONFIRMING &&
              manager.buttons[MOUSE_BUTTON_RIGHT].releaseQueued,
              "Expired right release queued, still CONFIRMING");
        CHECK(manager.buttons[MOUSE_BUTTON_MIDDLE].state == BTN_STATE_CONFIRMING,
              "Unexpired middle still held");
        CHECK(!manager.buttons[MOUSE_BUTTON_MIDDLE].releaseQueued,
              "Unexpired middle has no queued release");
        CHECK(manager.inject_count == 2, "Two releases queued");
        if (manager.inject_count == 2)
        {
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP &&
                  manager.inject_queue[1].input.mi.dwFlags == MOUSEEVENTF_RIGHTUP,
                  "LEFTUP then RIGHTUP");
            CHECK(manager.inject_queue[0].kind == DEBOUNCE_INJECT_PENDING_RELEASE &&
                  manager.inject_queue[1].kind == DEBOUNCE_INJECT_PENDING_RELEASE,
                  "both entries are pending-release confirmations");
        }
    }

    /* Test 40: the Smart Drag migration decision. */
    TEST("Smart Drag migration combinations");
    CHECK(settings_resolve_smart_drag(true, true, true, false, false),
          "Per-button 1 wins over a legacy 0");
    CHECK(!settings_resolve_smart_drag(true, false, true, true, true),
          "Per-button 0 wins over a legacy 1");
    CHECK(settings_resolve_smart_drag(false, false, true, true, true),
          "Legacy 1 turns the left button on");
    CHECK(!settings_resolve_smart_drag(false, false, true, true, false),
          "Legacy 1 leaves the other buttons off");
    CHECK(!settings_resolve_smart_drag(false, false, true, false, true),
          "Legacy 0 turns the left button off");
    CHECK(!settings_resolve_smart_drag(false, false, true, false, false),
          "Legacy 0 leaves the other buttons off");
    CHECK(settings_resolve_smart_drag(false, false, false, false, true),
          "Fresh install keeps the left button on");
    CHECK(!settings_resolve_smart_drag(false, false, false, false, false),
          "Fresh install keeps the other buttons off");

    /* Test 40: the 5px drag threshold is a boundary, not an approximate hint. */
    TEST("Drag distance boundary: 4px passes, 6px triggers");
    debounce_reset_statistics(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);

    MouseEvent down40a = {0};
    down40a.button = MOUSE_BUTTON_LEFT;
    down40a.timestamp = 24000000;
    down40a.is_down = true;
    down40a.x = 100;
    down40a.y = 100;
    CHECK(!debounce_process_event(&manager, &down40a), "First DOWN passes");

    MouseEvent up40a = down40a;
    up40a.is_down = false;
    up40a.timestamp = 24050000;
    up40a.x = 104;                 /* 4px: below the 5px boundary */
    CHECK(!debounce_process_event(&manager, &up40a), "4px release passes");

    MouseEvent down40b = down40a;
    down40b.timestamp = 24200000;  /* 150ms after the first release */
    CHECK(!debounce_process_event(&manager, &down40b), "Second DOWN passes");

    MouseEvent up40b = down40b;
    up40b.is_down = false;
    up40b.timestamp = 24250000;    /* 50ms after the DOWN, not before it */
    up40b.x = 106;                 /* 6px: above the 5px boundary */
    CHECK(debounce_process_event(&manager, &up40b), "6px release held");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
          "6px enters CONFIRMING");
    debounce_reset_statistics(&manager);

    /* Test 41: a bounce 60ms after the release must still be inside the
       150ms window. This is the regression that 50ms caused in 1.0.4. */
    TEST("60ms bounce stays inside the 150ms confirm window");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);

    MouseEvent down41 = {0};
    down41.button = MOUSE_BUTTON_LEFT;
    down41.timestamp = 25000000;
    down41.is_down = true;
    down41.x = 100;
    down41.y = 100;
    CHECK(!debounce_process_event(&manager, &down41), "Drag DOWN passes");

    MouseEvent up41 = down41;
    up41.is_down = false;
    up41.timestamp = 25300000;    /* 300ms hold */
    up41.x = 120;                 /* 20px move */
    CHECK(debounce_process_event(&manager, &up41), "Drag release held");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
          "State CONFIRMING");

    uint64_t now41 = debounce_get_timestamp(&manager);
    manager.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = now41 - 60000; /* 60ms ago */
    debounce_check_deferred_releases(&manager);
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
          "Still held at 60ms");
    CHECK(manager.inject_count == 0, "No release queued at 60ms");

    MouseEvent bounce41 = {0};
    bounce41.button = MOUSE_BUTTON_LEFT;
    bounce41.timestamp = now41;
    bounce41.is_down = true;
    bounce41.x = 120;
    bounce41.y = 100;
    CHECK(debounce_process_event(&manager, &bounce41), "Bounce DOWN swallowed");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
          "Back to PRESSED, drag kept");
    CHECK(manager.buttons[MOUSE_BUTTON_LEFT].downTime == down41.timestamp,
          "Original downTime kept");
    debounce_reset_statistics(&manager);

    /* The replay batch must be identifiable by a test hook: the driver's
       synthetic input and MouseFix's own replay are both LLMHF_INJECTED,
       so the tag is the only reliable distinction. */
    TEST("Injected inputs carry the MouseFix tag");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        uint64_t t = 201000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000; /* slow click, no move */
        debounce_process_event(&manager, &up);

        MouseEvent next_down = down;
        next_down.timestamp = t + 330000;
        debounce_process_event(&manager, &next_down); /* triggers replay */

        CHECK(manager.inject_count == 2, "replay UP+DOWN queued");
        if (manager.inject_count == 2)
        {
            CHECK(manager.inject_queue[0].input.mi.dwExtraInfo == MOUSEFIX_INJECT_MAGIC,
                  "replay UP is tagged");
            CHECK(manager.inject_queue[1].input.mi.dwExtraInfo == MOUSEFIX_INJECT_MAGIC,
                  "replay DOWN is tagged");
        }
    }
    debounce_reset_statistics(&manager);

    /* A failed TaskDialog must not count as "already asked"; one attempt per
       run, then next launch may retry. */
    TEST("Review gate: one attempt per run");
    {
        ReviewDecisionInput in = {0};
        in.cumulative_blocks = REVIEW_BLOCK_THRESHOLD;
        CHECK(review_gate_should_attempt(false, false, &in),
              "attempt when not prompted and not attempted");
        CHECK(!review_gate_should_attempt(false, true, &in),
              "no second attempt in the same run");
        CHECK(!review_gate_should_attempt(true, false, &in),
              "no attempt after a successful prompt");
    }

    /* Slow click followed by a press whose up arrives before the injected
       replay. Without the gate the target sees UP, UP, DOWN and the button
       appears held until the next click. */
    TEST("Replay race: physical UP waits for the replayed batch");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 203000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "first DOWN passes");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000; /* slow click, no move */
        CHECK(debounce_process_event(&manager, &up), "slow UP held");

        MouseEvent next_down = down;
        next_down.timestamp = t + 330000;
        CHECK(debounce_process_event(&manager, &next_down),
              "press inside the confirm window swallowed");
        CHECK(manager.inject_count == 2, "replay UP+DOWN queued");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].replayInflight,
              "replay is in flight");

        clear_queue(&manager); /* the worker took the batch but is slow */

        MouseEvent final_up = down;
        final_up.is_down = false;
        final_up.timestamp = t + 340000;
        CHECK(debounce_process_event(&manager, &final_up),
              "physical UP is held behind the replay");
        CHECK(manager.inject_count == 0, "no out-of-order UP queued");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].upGated,
              "UP is marked gated");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "state stays PRESSED while gated");

        manager.buttons[MOUSE_BUTTON_LEFT].replayInflight = false; /* worker done */
        debounce_check_deferred_releases(&manager);
        CHECK(manager.inject_count == 1, "gated UP queued after the replay");
        if (manager.inject_count == 1)
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
                  "queued event is LEFTUP");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "state IDLE after the gated release");
        CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].upGated, "gate cleared");
    }
    debounce_reset_statistics(&manager);

    TEST("Replay stall timeout releases the gated UP");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
        manager.buttons[MOUSE_BUTTON_LEFT].upGated = true;
        manager.buttons[MOUSE_BUTTON_LEFT].replayInflight = true;
        manager.buttons[MOUSE_BUTTON_LEFT].gatedUpTime =
            debounce_get_timestamp(&manager) - 1100000ULL; /* 1.1s ago */
        debounce_check_deferred_releases(&manager);
        CHECK(manager.inject_count == 1, "UP released after the stall timeout");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "state reset after the timeout");
        CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].upGated,
              "gate cleared after the timeout");
    }
    debounce_reset_statistics(&manager);

    TEST("set_monitored(false) flushes a gated UP");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 205000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        debounce_process_event(&manager, &up); /* held */

        MouseEvent next_down = down;
        next_down.timestamp = t + 330000;
        debounce_process_event(&manager, &next_down); /* replay queued */
        clear_queue(&manager);

        MouseEvent final_up = down;
        final_up.is_down = false;
        final_up.timestamp = t + 340000;
        CHECK(debounce_process_event(&manager, &final_up), "UP gated");

        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, false);
        CHECK(manager.inject_count == 1, "gated UP queued on disable");
        if (manager.inject_count == 1)
            CHECK(manager.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
                  "queued event is LEFTUP");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "state reset on disable");
        CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].upGated,
              "gate cleared on disable");
    }
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_reset_statistics(&manager);

    TEST("Queue overflow keeps a replay release available for retry");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP - 1;
    manager.droppedBatches = 0;
    {
        uint64_t t = 207000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        debounce_process_event(&manager, &down);

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        debounce_process_event(&manager, &up);

        MouseEvent next_down = down;
        next_down.timestamp = t + 330000;
        CHECK(debounce_process_event(&manager, &next_down),
              "press swallowed even when the queue is full");
        CHECK(manager.inject_count == DEBOUNCE_INJECT_QUEUE_CAP - 1,
              "queue not partially written");
        CHECK(manager.droppedBatches == 1, "dropped batch counted");
        CHECK(debounce_get_dropped_batches(&manager) == 1,
              "dropped batch accessor reports the count");
        CHECK(debounce_get_dropped_batches(NULL) == 0,
              "dropped batch accessor tolerates a null manager");
        {
            DebounceManager uninit = {0};
            CHECK(debounce_get_dropped_batches(&uninit) == 0,
                  "dropped batch accessor tolerates an uninitialised manager");
        }
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "held release remains pending");
        CHECK(!manager.buttons[MOUSE_BUTTON_LEFT].replayInflight,
              "no phantom in-flight replay");

        clear_queue(&manager);
        debounce_check_deferred_releases(&manager);
        CHECK(manager.inject_count == 1, "release retried after room appears");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING &&
              manager.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "retried release waits for the worker to confirm it");
    }
    clear_queue(&manager);
    debounce_reset_statistics(&manager);

    TEST("Queue overflow on a held release keeps CONFIRMING");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;
        manager.droppedBatches = 0;
        manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_LEFT].confirmStartTime =
            debounce_get_timestamp(&manager) - 200000ULL;
        debounce_check_deferred_releases(&manager);
        CHECK(manager.droppedBatches == 1, "dropped release counted");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "release state kept for retry");

        clear_queue(&manager);
        debounce_check_deferred_releases(&manager);
        CHECK(manager.inject_count == 1, "release queued on the next timer");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING &&
              manager.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "release stays gated until the worker confirms it");
    }
    clear_queue(&manager);
    debounce_reset_statistics(&manager);

    TEST("Queue overflow preserves configuration-triggered releases");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;
        manager.droppedBatches = 0;

        manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag = true;
        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, false);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "disable keeps the release after queue failure");
        clear_queue(&manager);
        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, false);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "disable retries and clears the release");

        debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
        manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;
        manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_RIGHT].releaseWasDrag = true;
        debounce_set_smart_drag(&manager, MOUSE_BUTTON_RIGHT, false);
        CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_CONFIRMING,
              "Smart Drag disable keeps the release after queue failure");
        clear_queue(&manager);
        debounce_set_smart_drag(&manager, MOUSE_BUTTON_RIGHT, false);
        CHECK(manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
              "Smart Drag disable retries and clears the release");

        manager.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        manager.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        manager.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;
        debounce_reset_statistics(&manager);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING &&
              manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_CONFIRMING,
              "reset keeps releases after queue failure");
        clear_queue(&manager);
        debounce_reset_statistics(&manager);
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE &&
              manager.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
              "reset retries and clears releases");
    }
    clear_queue(&manager);
    debounce_reset_statistics(&manager);

    TEST("Shutdown sends one UP for every mouse button");
    clear_queue(&manager);
    captured_count = 0;
    manager.send_input = stub_send_capture;
    CHECK(debounce_stop(&manager, 2000), "stop is a no-op without a worker");
    debounce_flush_all_ups(&manager);
    CHECK(captured_count == 5, "five ups sent");
    if (captured_count == 5)
    {
        CHECK(captured_inputs[0].mi.dwFlags == MOUSEEVENTF_LEFTUP, "left");
        CHECK(captured_inputs[1].mi.dwFlags == MOUSEEVENTF_RIGHTUP, "right");
        CHECK(captured_inputs[2].mi.dwFlags == MOUSEEVENTF_MIDDLEUP, "middle");
        CHECK(captured_inputs[3].mi.dwFlags == MOUSEEVENTF_XUP &&
              captured_inputs[3].mi.mouseData == XBUTTON1, "X1");
        CHECK(captured_inputs[4].mi.dwFlags == MOUSEEVENTF_XUP &&
              captured_inputs[4].mi.mouseData == XBUTTON2, "X2");
        CHECK(captured_inputs[0].mi.dwExtraInfo == MOUSEFIX_INJECT_MAGIC,
              "tagged");
    }
    manager.send_input = stub_send;

    TEST("Lost-input recovery releases held buttons");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "recovery init");
        clear_queue(&m);
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
        m.buttons[MOUSE_BUTTON_LEFT].replayInflight = true;
        m.buttons[MOUSE_BUTTON_LEFT].wheelDirection = 3; /* recovered buttons reset it */
        m.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued = true;
        m.buttons[MOUSE_BUTTON_WHEEL].wheelDirection = 1; /* idle pseudo-button keeps it */
        CHECK(debounce_recover_from_lost_input(&m), "all UPs queued");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "left reset to IDLE");
        CHECK(m.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE, "right reset to IDLE");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].replayInflight, "inflight flag cleared");
        CHECK(!m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued, "queued release gate cleared");
        CHECK(m.inject_count >= 2, "one UP queued per held button");
        CHECK(m.inject_count <= MOUSE_BUTTON_COUNT, "no UP for idle buttons");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].wheelDirection == 0,
              "recovered button clears its wheel baseline");
        CHECK(m.buttons[MOUSE_BUTTON_WHEEL].wheelDirection == 1,
              "idle wheel keeps its reversal baseline");
        debounce_cleanup(&m);
    }

    TEST("Lost-input recovery retries when the inject queue is full");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "recovery retry init");
        clear_queue(&m);
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_PRESSED;
        m.inject_count = DEBOUNCE_INJECT_QUEUE_CAP;      /* worker is stuck */
        CHECK(!debounce_recover_from_lost_input(&m),
              "recovery reports the deferred batch");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "state is kept while the queue is full");
        CHECK(debounce_has_pending_releases(&m), "the release timer stays armed");

        clear_queue(&m);                                 /* worker drained */
        debounce_check_deferred_releases(&m);
        CHECK(m.inject_count >= 1, "the UP is queued on the retry");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "the button is released after the retry");
        CHECK(!m.recoveryPending, "the pending flag is cleared");
        debounce_cleanup(&m);
    }

    TEST("A drag press during a queued release is replayed after it");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "queued drag replay init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 6000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 6000000 - 151000;
        m.buttons[MOUSE_BUTTON_LEFT].releaseWasDrag = true;
        debounce_check_deferred_releases(&m);            /* queues the release */
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "the release is queued");

        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.is_down = true;
        down.timestamp = m.test_time_us + 100000;
        CHECK(debounce_process_event(&m, &down),
              "the press is swallowed and replayed");
        CHECK(m.inject_count == 3, "release then replay up+down are queued");
        CHECK(m.inject_queue[0].kind == DEBOUNCE_INJECT_PENDING_RELEASE,
              "release first");
        CHECK(m.inject_queue[2].kind == DEBOUNCE_INJECT_REPLAY_END,
              "replay last");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "the replayed press owns the button");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].replayInflight, "the replay is in flight");
        debounce_cleanup(&m);
    }

    TEST("Settings round-trip under a real registry key");
    {
        wchar_t path[128];
        StringCchPrintfW(path, ARRAYSIZE(path),
                         L"Software\\MouseFixTests\\%lu_roundtrip",
                         (unsigned long)GetCurrentProcessId());
        RegDeleteTreeW(HKEY_CURRENT_USER, path);

        HKEY key = NULL;
        LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL);
        REGISTRY_FIXTURE_OK(opened, "test key created");
        if (opened == ERROR_SUCCESS)
        {
            SettingsData outgoing = {0};
            for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
            {
                outgoing.buttons[i].threshold_ms = 21 + (uint32_t)i;
                outgoing.buttons[i].monitored = (i % 2) == 0;
                outgoing.buttons[i].smart_drag_enabled = i >= 3;
            }
            outgoing.cumulative_blocks = 12345;
            outgoing.review_prompted = true;
            outgoing.trial_expired_notified = true;

            CHECK(settings_save(key, &outgoing), "settings save succeeds");
            SettingsData incoming = {0};
            for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
                incoming.buttons[i].threshold_ms = 99;
            CHECK(settings_load(key, &incoming), "settings load succeeds");
            bool same = true;
            for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
            {
                same = same &&
                       incoming.buttons[i].threshold_ms == outgoing.buttons[i].threshold_ms &&
                       incoming.buttons[i].monitored == outgoing.buttons[i].monitored &&
                       incoming.buttons[i].smart_drag_enabled == outgoing.buttons[i].smart_drag_enabled;
            }
            CHECK(same, "button settings round-trip");
            CHECK(incoming.cumulative_blocks == outgoing.cumulative_blocks &&
                  incoming.review_prompted && incoming.trial_expired_notified,
                  "bookkeeping round-trips");
            DWORD type = 0;
            DWORD size = 0;
            CHECK(RegQueryValueExW(key, L"InstallTime", NULL, &type, NULL, &size) ==
                  ERROR_FILE_NOT_FOUND,
                  "obsolete InstallTime is removed");
            RegCloseKey(key);
        }
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }

    TEST("Missing settings preserve caller defaults");
    {
        wchar_t path[128];
        StringCchPrintfW(path, ARRAYSIZE(path),
                         L"Software\\MouseFixTests\\%lu_missing",
                         (unsigned long)GetCurrentProcessId());
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
        HKEY key = NULL;
        LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL);
        REGISTRY_FIXTURE_OK(opened, "empty test key created");
        if (opened == ERROR_SUCCESS)
        {
            SettingsData data = {0};
            for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
            {
                data.buttons[i].threshold_ms = 77;
                data.buttons[i].monitored = true;
                data.buttons[i].smart_drag_enabled = true;
            }
            CHECK(settings_load(key, &data), "missing values are not an error");
            CHECK(data.buttons[0].threshold_ms == 77 && data.buttons[0].monitored &&
                  data.buttons[0].smart_drag_enabled,
                  "missing values keep defaults");
            RegCloseKey(key);
        }
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }

    TEST("Legacy Smart Drag migration loads correctly");
    {
        wchar_t path[128];
        StringCchPrintfW(path, ARRAYSIZE(path),
                         L"Software\\MouseFixTests\\%lu_legacy",
                         (unsigned long)GetCurrentProcessId());
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
        HKEY key = NULL;
        LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL);
        REGISTRY_FIXTURE_OK(opened, "legacy test key created");
        if (opened == ERROR_SUCCESS)
        {
            DWORD legacy = 1;
            RegSetValueExW(key, L"HybridHeuristic", 0, REG_DWORD,
                           (const BYTE *)&legacy, sizeof(legacy));

            SettingsData data = {0};
            CHECK(settings_load(key, &data), "legacy value loads");
            CHECK(data.buttons[MOUSE_BUTTON_LEFT].smart_drag_enabled,
                  "legacy value enables the left button");
            CHECK(!data.buttons[MOUSE_BUTTON_RIGHT].smart_drag_enabled &&
                  !data.buttons[MOUSE_BUTTON_MIDDLE].smart_drag_enabled,
                  "legacy value leaves other buttons off");
            CHECK(settings_save(key, &data), "migrated settings save");
            DWORD type = 0;
            DWORD size = 0;
            CHECK(RegQueryValueExW(key, L"HybridHeuristic", NULL, &type, NULL, &size) ==
                  ERROR_FILE_NOT_FOUND,
                  "legacy value is removed after a successful save");
            RegCloseKey(key);
        }
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }

    TEST("Read-only save fails without deleting migration data");
    {
        wchar_t path[128];
        StringCchPrintfW(path, ARRAYSIZE(path),
                         L"Software\\MouseFixTests\\%lu_readonly",
                         (unsigned long)GetCurrentProcessId());
        RegDeleteTreeW(HKEY_CURRENT_USER, path);

        HKEY write_key = NULL;
        LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &write_key, NULL);
        REGISTRY_FIXTURE_OK(opened, "read-only fixture created");
        if (opened == ERROR_SUCCESS)
        {
            DWORD legacy = 1;
            DWORD smart = 1;
            RegSetValueExW(write_key, L"HybridHeuristic", 0, REG_DWORD,
                           (const BYTE *)&legacy, sizeof(legacy));
            RegSetValueExW(write_key, L"Btn0_SmartDrag", 0, REG_DWORD,
                           (const BYTE *)&smart, sizeof(smart));
            RegCloseKey(write_key);
        }

        HKEY read_key = NULL;
        /* Reading the fixture back is only meaningful if it was created. On a
           restricted account the create above was denied, so report the same
           skip instead of a misleading "file not found". */
        LONG open_status = opened;
        if (open_status == ERROR_SUCCESS)
            open_status = RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &read_key);
        REGISTRY_FIXTURE_OK(open_status, "read-only key opened");
        if (open_status == ERROR_SUCCESS)
        {
            SettingsData data = {0};
            SetLastError(ERROR_SUCCESS);
            CHECK(!settings_save(read_key, &data), "read-only save fails");
            CHECK(GetLastError() != ERROR_SUCCESS, "read-only save reports an error");
            RegCloseKey(read_key);
        }

        HKEY verify_key = NULL;
        opened = RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &verify_key);
        if (opened == ERROR_SUCCESS)
        {
            DWORD value = 0;
            DWORD size = sizeof(value);
            CHECK(RegQueryValueExW(verify_key, L"HybridHeuristic", NULL, NULL,
                                   (BYTE *)&value, &size) == ERROR_SUCCESS && value == 1,
                  "legacy value survives failed save");
            size = sizeof(value);
            CHECK(RegQueryValueExW(verify_key, L"Btn0_SmartDrag", NULL, NULL,
                                   (BYTE *)&value, &size) == ERROR_SUCCESS && value == 1,
                  "per-button value survives failed save");
            RegCloseKey(verify_key);
        }
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }

    TEST("Malformed value reports an error and keeps the default");
    {
        wchar_t path[128];
        StringCchPrintfW(path, ARRAYSIZE(path),
                         L"Software\\MouseFixTests\\%lu_malformed",
                         (unsigned long)GetCurrentProcessId());
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
        HKEY key = NULL;
        LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL);
        REGISTRY_FIXTURE_OK(opened, "malformed test key created");
        if (opened == ERROR_SUCCESS)
        {
            const wchar_t *bad = L"fifty";
            RegSetValueExW(key, L"Btn0_Threshold", 0, REG_SZ,
                           (const BYTE *)bad, (DWORD)((wcslen(bad) + 1) * sizeof(wchar_t)));

            SettingsData data = {0};
            data.buttons[0].threshold_ms = 77;
            CHECK(!settings_load(key, &data), "malformed value is reported");
            CHECK(data.buttons[0].threshold_ms == 77, "malformed value keeps the default");
            RegCloseKey(key);
        }
        RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }

    TEST("Input box centers in a negative-origin work area");
    {
        RECT work = {-1920, 0, 0, 1080};
        POINT p = ui_center_in_workarea(&work, 320, 160);
        CHECK(p.x == -1120 && p.y == 460, "second monitor centered");
    }
    TEST("Input box centers in the primary work area");
    {
        RECT work = {0, 0, 1920, 1040};
        POINT p = ui_center_in_workarea(&work, 320, 160);
        CHECK(p.x == 800 && p.y == 440, "primary centered");
    }

    TEST("Input box layout scales with the target DPI");
    {
        InputBoxLayout normal = ui_make_input_box_layout(96);
        CHECK(normal.window.right == 320 && normal.window.bottom == 160,
              "96 DPI window is 320x160");
        CHECK(normal.label.left == 20 && normal.edit.top == 50 && normal.ok.right == 150,
              "96 DPI controls use base positions");

        InputBoxLayout medium = ui_make_input_box_layout(144);
        CHECK(medium.window.right == 480 && medium.window.bottom == 240,
              "144 DPI window is 480x240");
        CHECK(medium.label.left == 30 && medium.edit.top == 75 && medium.ok.right == 225,
              "144 DPI controls scale by 1.5");

        InputBoxLayout large = ui_make_input_box_layout(192);
        CHECK(large.window.right == 640 && large.window.bottom == 320,
              "192 DPI window is 640x320");
        CHECK(large.cancel.left == 320 && large.cancel.bottom == 240,
              "192 DPI controls scale by 2");
    }

    TEST("About layout uses the 96 DPI spec values");
    {
        int widths96[3] = {112, 88, 84};
        AboutLayout a = ui_make_about_layout(96, false, widths96, 3);
        CHECK(a.window.left == 0 && a.window.top == 0 &&
              a.window.right == 460 && a.window.bottom == 188,
              "about client size is 460x188");
        CHECK(a.icon.left == 24 && a.icon.top == 19 &&
              a.icon.right == 56 && a.icon.bottom == 51,
              "icon is 32x32 at (24,19)");
        CHECK(a.name.left == 68 && a.name.top == 14, "product name sits at (68,14)");
        CHECK(a.version.left == 68 && a.version.top == 39, "version line sits at (68,39)");
        CHECK(a.trial.right == a.trial.left && a.trial.bottom == a.trial.top,
              "no trial row outside trial/expired");
        CHECK(a.buttons[2].right == 436 && a.buttons[1].right + 8 == a.buttons[2].left,
              "buttons are right aligned with 8px gaps");
        CHECK(a.buttons[0].right + 8 == a.buttons[1].left,
              "the leftmost button also follows the 8px gap rule");
        CHECK(a.buttons[2].right - a.buttons[2].left == 84 &&
              a.buttons[1].right - a.buttons[1].left == 88 &&
              a.buttons[0].right - a.buttons[0].left == 112,
              "each button uses its measured width");
        CHECK(a.buttons[0].top == 136 && a.buttons[0].bottom == 164,
              "buttons sit at y=136 (H-52) and are 28px tall");
        CHECK(a.footer_separator.top == 104 &&
              a.footer_separator.bottom == a.footer_separator.top + 1 &&
              a.footer_separator.left == 1 && a.footer_separator.right == 459,
              "1px separator spans the client width at y=104 (H-84)");
        CHECK(a.copyright.left == 24 && a.copyright.top == 168 &&
              a.copyright.bottom == 183,
              "copyright owns the 15px row at (24, H-20)");
        CHECK(a.copyright.top >= a.buttons[0].bottom + 4,
              "the copyright starts at least 4px below the buttons");
        bool about_buttons_inside = true;
        for (int i = 0; i < 3; i++)
        {
            if (a.buttons[i].left < 0 || a.buttons[i].right > a.window.right ||
                a.buttons[i].top < 0 || a.buttons[i].bottom > a.window.bottom)
                about_buttons_inside = false;
        }
        CHECK(about_buttons_inside, "every about button stays inside the client area");
    }

    TEST("About layout adds the trial row and scales with DPI");
    {
        int widths96[3] = {112, 88, 84};
        AboutLayout trial = ui_make_about_layout(96, true, widths96, 3);
        CHECK(trial.window.right == 460 && trial.window.bottom == 214,
              "trial client size is 460x214");
        CHECK(trial.trial.left == 24 && trial.trial.top == 70,
              "trial line sits at (24,70)");
        CHECK(trial.footer_separator.top == 130 && trial.buttons[0].top == 162 &&
              trial.copyright.top == 194,
              "footer separator, buttons and copyright follow the 20px taller client");

        int widths120[3] = {MulDiv(112, 120, 96), MulDiv(88, 120, 96), MulDiv(84, 120, 96)};
        AboutLayout a = ui_make_about_layout(120, false, widths120, 3);
        CHECK(a.window.right == MulDiv(460, 120, 96) &&
              a.window.bottom == MulDiv(188, 120, 96),
              "about client size scales by 1.25");
        CHECK(a.icon.left == MulDiv(24, 120, 96) &&
              a.icon.bottom == MulDiv(51, 120, 96),
              "icon rect scales by 1.25");
        CHECK(a.buttons[2].right == a.window.right - MulDiv(24, 120, 96),
              "buttons stay 24 scaled px from the right edge");
        CHECK(a.footer_separator.top == a.window.bottom - MulDiv(84, 120, 96),
              "separator stays 84 scaled px above the bottom");
        AboutLayout trial120 = ui_make_about_layout(120, true, widths120, 3);
        CHECK(trial120.window.bottom == MulDiv(214, 120, 96),
              "trial client height scales by 1.25");

        int widths144[3] = {MulDiv(112, 144, 96), MulDiv(88, 144, 96), MulDiv(84, 144, 96)};
        AboutLayout large = ui_make_about_layout(144, false, widths144, 3);
        AboutLayout trial144 = ui_make_about_layout(144, true, widths144, 3);
        CHECK(large.window.right == MulDiv(460, 144, 96) &&
              large.window.bottom == MulDiv(188, 144, 96) &&
              trial144.window.bottom == MulDiv(214, 144, 96),
              "about client size scales by 1.5 for normal and trial");
        CHECK(ui_make_about_layout(0, false, widths96, 3).window.right == 460,
              "dpi 0 defaults to the 96 DPI reference");
        AboutLayout missing = ui_make_about_layout(96, false, NULL, 3);
        CHECK(IsRectEmpty(&missing.buttons[0]) && IsRectEmpty(&missing.buttons[1]) &&
              IsRectEmpty(&missing.buttons[2]),
              "missing widths leave every about button rect empty");
    }

    /* Review finding C1: the copyright used to share the H-52..H-24 button
       band, so English button widths (wide system fonts) overlapped it. The
       copyright now owns the bottom row below the buttons and no measured
       width can collide with it. */
    TEST("About layout keeps the copyright below the button row");
    {
        int widths_en[3] = {119, 108, 87};

        for (int t = 0; t < 2; t++)
        {
            bool trial = t == 1;
            AboutLayout a = ui_make_about_layout(96, trial, widths_en, 3);
            char msg[160];

            snprintf(msg, ARRAYSIZE(msg), "%s: copyright starts at least 4px below the buttons",
                     trial ? "trial" : "normal");
            CHECK(a.copyright.top >= a.buttons[0].bottom + 4, msg);

            snprintf(msg, ARRAYSIZE(msg), "%s: the three EN buttons do not overlap each other",
                     trial ? "trial" : "normal");
            CHECK(a.buttons[0].right < a.buttons[1].left &&
                  a.buttons[1].right < a.buttons[2].left, msg);

            snprintf(msg, ARRAYSIZE(msg), "%s: the button row ends above the copyright row",
                     trial ? "trial" : "normal");
            CHECK(a.buttons[2].bottom <= a.copyright.top, msg);

            bool inside = true;
            const RECT *rects[] = {&a.icon, &a.name, &a.version, &a.trial,
                                   &a.footer_separator, &a.copyright,
                                   &a.buttons[0], &a.buttons[1], &a.buttons[2]};
            for (int i = 0; i < (int)ARRAYSIZE(rects); i++)
            {
                if (rects[i]->left < 0 || rects[i]->right > a.window.right ||
                    rects[i]->top < 0 || rects[i]->bottom > a.window.bottom)
                    inside = false;
            }
            snprintf(msg, ARRAYSIZE(msg), "%s: every about rect stays inside the client",
                     trial ? "trial" : "normal");
            CHECK(inside, msg);
        }

        int widths_zh[3] = {112, 88, 84};
        AboutLayout zh = ui_make_about_layout(96, false, widths_zh, 3);
        CHECK(zh.copyright.top >= zh.buttons[0].bottom + 4 && zh.window.bottom == 188,
              "the narrower ZH widths also keep the copyright on its own row");

        int widths120[3] = {MulDiv(119, 120, 96), MulDiv(108, 120, 96), MulDiv(87, 120, 96)};
        AboutLayout medium = ui_make_about_layout(120, false, widths120, 3);
        CHECK(medium.window.bottom == MulDiv(188, 120, 96) &&
              medium.footer_separator.top == medium.window.bottom - MulDiv(84, 120, 96) &&
              medium.buttons[0].top == medium.window.bottom - MulDiv(52, 120, 96),
              "the compact footer scales at 120 DPI");

        int widths144[3] = {MulDiv(119, 144, 96), MulDiv(108, 144, 96), MulDiv(87, 144, 96)};
        AboutLayout big = ui_make_about_layout(144, false, widths144, 3);
        CHECK(big.copyright.top >= big.buttons[0].bottom + MulDiv(4, 144, 96) &&
              big.copyright.bottom <= big.window.bottom,
              "the own-row layout and its 4px gap scale with DPI");
    }

    /* D5: full/unknown licenses pass button_count == 2, so the layout has to
       right-align copy/issues and leave the store rect empty. */
    TEST("About layout right-aligns the two-button footer without the store entry");
    {
        int widths_en[2] = {119, 108};

        for (int t = 0; t < 2; t++)
        {
            bool trial = t == 1;
            AboutLayout a = ui_make_about_layout(96, trial, widths_en, 2);
            char msg[160];

            snprintf(msg, ARRAYSIZE(msg), "%s: the two-button client keeps the compact height",
                     trial ? "trial" : "normal");
            CHECK(a.window.right == 460 && a.window.bottom == (trial ? 214 : 188), msg);

            snprintf(msg, ARRAYSIZE(msg), "%s: issues becomes the rightmost button",
                     trial ? "trial" : "normal");
            CHECK(a.buttons[1].right == 436 && a.buttons[0].right + 8 == a.buttons[1].left, msg);

            snprintf(msg, ARRAYSIZE(msg), "%s: the hidden store rect stays empty",
                     trial ? "trial" : "normal");
            CHECK(IsRectEmpty(&a.buttons[2]), msg);

            snprintf(msg, ARRAYSIZE(msg), "%s: the two-button footer keeps its row",
                     trial ? "trial" : "normal");
            CHECK(a.buttons[1].top == a.window.bottom - 52 &&
                  a.buttons[1].bottom == a.buttons[1].top + 28 &&
                  a.copyright.top >= a.buttons[0].bottom + 4, msg);

            bool inside = true;
            const RECT *rects[] = {&a.icon, &a.name, &a.version, &a.trial,
                                   &a.footer_separator, &a.copyright,
                                   &a.buttons[0], &a.buttons[1]};
            for (int i = 0; i < (int)ARRAYSIZE(rects); i++)
            {
                if (rects[i]->left < 0 || rects[i]->right > a.window.right ||
                    rects[i]->top < 0 || rects[i]->bottom > a.window.bottom)
                    inside = false;
            }
            snprintf(msg, ARRAYSIZE(msg), "%s: every two-button rect stays inside the client",
                     trial ? "trial" : "normal");
            CHECK(inside, msg);
        }
    }

    /* The store gate lives in AboutWindowInfo and the pure layout seam only
       sees button_count, so this unit test (which creates no GDI windows) pins
       the public contract compile/behaviour instead: the field exists, the
       action enum is unchanged, and hiding the store button leaves every
       non-store rect alone. */
    TEST("About store gating compiles against the public contract");
    {
        AboutWindowInfo info;
        int widths[3] = {119, 108, 87};

        ZeroMemory(&info, sizeof(info));
        info.trial_line = L"trial";
        info.show_store = true;
        CHECK(info.show_store, "AboutWindowInfo exposes the show_store gate after trial_line");
        info.show_store = false;
        CHECK(!info.show_store && info.trial_line != NULL,
              "clearing show_store leaves the strings untouched");
        int open_store_value = (int)ABOUT_ACTION_OPEN_STORE;
        int none_value = (int)ABOUT_ACTION_NONE;
        CHECK(open_store_value == 3 && none_value == 0,
              "the About action values are unchanged by the store gate");

        AboutLayout two = ui_make_about_layout(96, false, widths, 2);
        AboutLayout three = ui_make_about_layout(96, false, widths, 3);
        CHECK(two.window.right == three.window.right &&
              two.window.bottom == three.window.bottom &&
              two.footer_separator.top == three.footer_separator.top &&
              two.copyright.top == three.copyright.top &&
              two.buttons[0].top == three.buttons[0].top,
              "the hidden store button does not change the non-store layout");
    }

    TEST("Stats layout uses the 96 DPI spec values");
    {
        StatsLayout s = ui_make_stats_layout(96, false, 1, 120);
        CHECK(s.window.left == 0 && s.window.top == 0 &&
              s.window.right == 470 && s.window.bottom == 406,
              "stats client size is 470x406 for one key-source line");
        CHECK(s.session_label.left == 24 && s.session_label.top == 20,
              "session label sits at (24,20)");
        CHECK(s.session_value.left == 24 && s.session_value.top == 34,
              "session value sits at (24,34)");
        CHECK(s.session_value.bottom - s.session_value.top == 30,
              "session value is 30px tall so the 24px font's comma descender is not clipped");
        CHECK(s.cumulative.left == 24 && s.cumulative.top == 70,
              "cumulative line sits at (24,70)");
        CHECK(s.bar.left == 24 && s.bar.right == 470 - 24 &&
              s.bar.top == 96 && s.bar.bottom == 104,
              "bar spans 24..W-24 at y 96 with height 8");
        CHECK(s.why_label.left == 24 && s.why_label.top == 116,
              "why label sits at (24,116)");
        CHECK(s.type_label[0].top == 136 && s.type_label[2].top == 136 + 92,
              "three type rows start at 136 and are 46 apart");
        CHECK(s.type_dot[0].left == 24 && s.type_dot[0].top == 140 &&
              s.type_dot[0].right - s.type_dot[0].left == 8 &&
              s.type_dot[0].bottom - s.type_dot[0].top == 8,
              "type dot is 8x8 at (24, y+4)");
        CHECK(s.type_label[0].left == 40 && s.type_desc[0].left == 40 &&
              s.type_desc[0].top == 136 + 18,
              "type label and description sit at x=40, description at y+18");
        CHECK(s.type_count[0].right == 470 - 24 && s.type_percent[0].right == 470 - 24 &&
              s.type_count[0].top == 136 && s.type_percent[0].top == 136 + 18,
              "count and percent are right aligned to W-24");
        CHECK(s.keys_label.left == 24 && s.keys_label.top == 300,
              "key-source label sits at (24,300)");
        CHECK(s.keys_text.left == 24 && s.keys_text.top == 316 &&
              s.keys_text.right == 470 - 48,
              "key-source text sits at (24,316) with width W-48");
        CHECK(s.footer_separator.top == s.window.bottom - 64 &&
              s.footer_separator.left == 1 && s.footer_separator.right == 469,
              "separator at H-64 spans 1..W-1");
        CHECK(s.reset_button.left == 24 && s.reset_button.top == s.window.bottom - 52 &&
              s.reset_button.right == 24 + 120 &&
              s.reset_button.bottom - s.reset_button.top == 28,
              "reset button is 28px tall at (24, H-52) with the measured width");
        CHECK(s.reset_note.right == 470 - 24 && s.reset_note.top == s.window.bottom - 40,
              "reset note is right aligned at H-40");
    }

    TEST("Stats layout grows with a second key-source line");
    {
        StatsLayout s1 = ui_make_stats_layout(96, false, 1, 120);
        StatsLayout s2 = ui_make_stats_layout(96, false, 2, 120);
        CHECK(s2.window.bottom == 424, "second line adds 18px to the client height");
        CHECK(s2.keys_text.bottom - s2.keys_text.top == 36,
              "two key-source lines are twice as tall");
        CHECK(s2.keys_text.bottom - s1.keys_text.bottom == 18,
              "the key-source text grows by one line height");
        CHECK(s2.footer_separator.top == 424 - 64, "footer follows the taller client");
        CHECK(s2.reset_button.top == 424 - 52, "reset row follows the taller client");
        CHECK(ui_make_stats_layout(96, false, 0, 120).window.bottom == 406,
              "key_lines below one clamps to one line");
    }

    TEST("Stats empty layout hides the detail sections");
    {
        StatsLayout e = ui_make_stats_layout(96, true, 1, 120);
        CHECK(e.window.right == 470 && e.window.bottom == 166,
              "empty client size is 470x166");
        CHECK(e.session_label.top == 20 && e.session_value.top == 34 &&
              e.cumulative.top == 68,
              "empty summary keeps the compact positions");
        CHECK(e.footer_separator.top == 96 && e.footer_separator.bottom == 97,
              "empty separator sits at y=96");
        CHECK(IsRectEmpty(&e.bar), "empty layout has no bar");
        bool types_empty = true;
        for (int i = 0; i < 3; i++)
        {
            if (!IsRectEmpty(&e.type_dot[i]) || !IsRectEmpty(&e.type_label[i]) ||
                !IsRectEmpty(&e.type_desc[i]) || !IsRectEmpty(&e.type_count[i]) ||
                !IsRectEmpty(&e.type_percent[i]))
                types_empty = false;
        }
        CHECK(types_empty, "empty layout has no type rows");
        CHECK(IsRectEmpty(&e.keys_label) && IsRectEmpty(&e.keys_text),
              "empty layout has no key-source text");
        CHECK(IsRectEmpty(&e.reset_button) && IsRectEmpty(&e.reset_note),
              "empty layout has no reset row");
        CHECK(IsRectEmpty(&e.why_label), "empty layout has no why label");
    }

    TEST("Stats layout scales with DPI");
    {
        StatsLayout s = ui_make_stats_layout(144, false, 2, 180);
        CHECK(s.window.right == MulDiv(470, 144, 96) &&
              s.window.bottom == MulDiv(424, 144, 96),
              "stats client size scales by 1.5");
        CHECK(s.bar.left == MulDiv(24, 144, 96) && s.bar.top == MulDiv(96, 144, 96) &&
              s.bar.bottom - s.bar.top == MulDiv(8, 144, 96),
              "bar geometry scales by 1.5");
        CHECK(s.type_label[1].top - s.type_label[0].top == MulDiv(46, 144, 96),
              "row spacing scales by 1.5");
        CHECK(s.reset_button.top == s.window.bottom - MulDiv(52, 144, 96) &&
              s.reset_button.right == MulDiv(24, 144, 96) + 180,
              "reset button position scales while its measured width is unchanged");
        CHECK(ui_make_stats_layout(0, false, 1, 120).window.bottom == 406,
              "dpi 0 defaults to the 96 DPI reference");
        StatsLayout no_button = ui_make_stats_layout(96, false, 1, 0);
        CHECK(IsRectEmpty(&no_button.reset_button),
              "a zero reset width leaves the reset rect empty");
    }

    TEST("Tray add fails cleanly and reports it");
    {
        TrayIconManager tray = {0};
        tray.hwnd = (HWND)(uintptr_t)1;
        tray.notify_data.cbSize = sizeof(tray.notify_data);
        tray.notify_data.hIcon = CopyIcon(LoadIconW(NULL, IDI_APPLICATION));
        tray.shell_notify_icon = stub_notify;
        g_notify_count = 0;
        g_notify_fail_op = NIM_ADD;

        CHECK(!tray_icon_add(&tray), "NIM_ADD failure is returned");
        CHECK(!tray.added, "failed add is not marked added");
        g_notify_fail_op = (DWORD)-1;
        CHECK(tray_icon_add(&tray), "retry succeeds");
        CHECK(tray.added, "successful retry is marked added");
        tray_icon_remove(&tray);
    }

    TEST("Tray set-version failure removes the half-added icon");
    {
        TrayIconManager tray = {0};
        tray.hwnd = (HWND)(uintptr_t)1;
        tray.notify_data.cbSize = sizeof(tray.notify_data);
        tray.notify_data.hIcon = CopyIcon(LoadIconW(NULL, IDI_APPLICATION));
        tray.shell_notify_icon = stub_notify;
        g_notify_count = 0;
        g_notify_fail_op = NIM_SETVERSION;

        CHECK(!tray_icon_add(&tray), "NIM_SETVERSION failure is returned");
        CHECK(!tray.added, "half-added icon is not marked added");
        CHECK(notify_count(NIM_DELETE) == 1, "half-added icon is deleted");
        tray_icon_remove(&tray);
    }

    TEST("Tray restore returns the real add result");
    {
        TrayIconManager tray = {0};
        tray.hwnd = (HWND)(uintptr_t)1;
        tray.notify_data.cbSize = sizeof(tray.notify_data);
        tray.notify_data.hIcon = CopyIcon(LoadIconW(NULL, IDI_APPLICATION));
        tray.shell_notify_icon = stub_notify;
        g_notify_count = 0;
        g_notify_fail_op = NIM_ADD;

        CHECK(!tray_icon_restore(&tray), "failed restore is reported");
        g_notify_fail_op = (DWORD)-1;
        CHECK(tray_icon_restore(&tray), "later restore succeeds");
        CHECK(tray.added, "restored icon is marked added");
        tray_icon_remove(&tray);
    }

    TEST("Unadded tray balloons do not keep NIF_INFO");
    {
        TrayIconManager tray = {0};
        tray.hwnd = (HWND)(uintptr_t)1;
        tray.notify_data.cbSize = sizeof(tray.notify_data);
        tray.shell_notify_icon = stub_notify;
        g_notify_count = 0;
        g_notify_fail_op = (DWORD)-1;

        CHECK(!tray_icon_show_balloon(&tray, L"title", L"text", NIIF_INFO),
              "unadded balloon is not sent");
        CHECK((tray.notify_data.uFlags & NIF_INFO) == 0,
              "NIF_INFO is cleared on the unadded path");
    }

    TEST("Timed-out worker keeps its resources until it exits");
    {
        g_slow_worker_done = CreateEventW(NULL, FALSE, FALSE, NULL);
        CHECK(g_slow_worker_done != NULL, "worker done event");

        DebounceManager lifecycle;
        CHECK(debounce_init(&lifecycle), "lifecycle init");
        lifecycle.inject_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        CHECK(lifecycle.inject_event != NULL, "lifecycle event");
        lifecycle.inject_thread = CreateThread(NULL, 0, slow_worker, NULL, 0, NULL);
        CHECK(lifecycle.inject_thread != NULL, "lifecycle worker");

        CHECK(!debounce_stop(&lifecycle, 10), "stop reports timeout");
        CHECK(lifecycle.inject_thread != NULL, "timed-out handle is retained");
        debounce_cleanup(&lifecycle);
        CHECK(lifecycle.inject_thread != NULL, "cleanup does not forget a live worker");
        CHECK(lifecycle.inject_event != NULL, "event survives while worker may use it");
        CHECK(lifecycle.cs_ready && lifecycle.inject_cs_ready,
              "critical sections survive while worker may use them");

        CHECK(WaitForSingleObject(g_slow_worker_done, 2000) == WAIT_OBJECT_0,
              "worker signalled its exit");
        /* The worker sets the event just before it returns; wait for the
           thread object as well so cleanup cannot race those last
           instructions. */
        WaitForSingleObject(lifecycle.inject_thread, 2000);
        /* Cleanup's late-flush branch now injects through send_input; keep the
           test off the real SendInput path. */
        lifecycle.send_input = stub_send_capture;
        debounce_cleanup(&lifecycle);
        CHECK(lifecycle.inject_thread == NULL, "handle closes after the worker exits");
        CHECK(lifecycle.inject_event == NULL, "event closes after the worker exits");
        CHECK(!lifecycle.cs_ready && !lifecycle.inject_cs_ready,
              "critical sections close after the worker exits");

        CloseHandle(g_slow_worker_done);
        g_slow_worker_done = NULL;
    }

    TEST("Shell worker runs jobs in submit order");
    {
        ShellWorker worker = {0};
        FakeExecutor fake = {0};
        CHECK(shell_worker_init(&worker, fake_executor, &fake), "worker init");

        ShellJob tooltip = make_shell_job(SHELL_JOB_TRAY_TOOLTIP);
        StringCchCopyW(tooltip.a, SHELL_TEXT_CAP, L"tip");
        ShellJob balloon = make_shell_job(SHELL_JOB_BALLOON);
        StringCchCopyW(balloon.a, SHELL_TEXT_CAP, L"title");
        StringCchCopyW(balloon.b, SHELL_TEXT_CAP, L"body");
        balloon.balloon_flags = NIIF_INFO;
        ShellJob open_url = make_shell_job(SHELL_JOB_OPEN_URL);
        StringCchCopyW(open_url.a, SHELL_TEXT_CAP, L"https://example.invalid/");

        /* Hold the queue lock while submitting so all three jobs are queued
           before the worker can start: this asserts submit order, not how the
           scheduler interleaves batches. */
        EnterCriticalSection(&worker.cs);
        CHECK(shell_worker_submit(&worker, &tooltip), "tooltip queued");
        CHECK(shell_worker_submit(&worker, &balloon), "balloon queued");
        CHECK(shell_worker_submit(&worker, &open_url), "open-url queued");
        LeaveCriticalSection(&worker.cs);

        CHECK(shell_worker_stop(&worker, 2000), "worker joined");

        CHECK(fake.count == 3, "all three jobs ran");
        CHECK(fake.jobs[0].kind == SHELL_JOB_TRAY_TOOLTIP &&
                  wcscmp(fake.jobs[0].a, L"tip") == 0,
              "tooltip ran first");
        CHECK(fake.jobs[1].kind == SHELL_JOB_BALLOON &&
                  wcscmp(fake.jobs[1].a, L"title") == 0 &&
                  wcscmp(fake.jobs[1].b, L"body") == 0,
              "balloon ran second");
        CHECK(fake.jobs[1].balloon_flags == NIIF_INFO, "balloon flags survived");
        CHECK(fake.jobs[2].kind == SHELL_JOB_OPEN_URL &&
                  wcscmp(fake.jobs[2].a, L"https://example.invalid/") == 0,
              "open-url ran third");
    }

    TEST("Shell worker drains queued jobs on stop");
    {
        ShellWorker worker = {0};
        FakeExecutor fake = {0};
        CHECK(shell_worker_init(&worker, fake_executor, &fake), "worker init");

        ShellJob first = make_shell_job(SHELL_JOB_TRAY_REMOVE);
        ShellJob second = make_shell_job(SHELL_JOB_TRAY_REMOVE);
        /* Both jobs are queued before stop can be observed, so the test is
           about the drain contract, not a submit/stop scheduling race. */
        EnterCriticalSection(&worker.cs);
        CHECK(shell_worker_submit(&worker, &first), "first remove queued");
        CHECK(shell_worker_submit(&worker, &second), "second remove queued");
        LeaveCriticalSection(&worker.cs);

        CHECK(shell_worker_stop(&worker, 2000), "worker joined");
        CHECK(fake.count == 2, "both queued jobs ran before the join");
    }

    TEST("Shell worker drains jobs queued before a timed-out stop");
    {
        GatedExecutor gated = {0};
        gated.entered = CreateEventW(NULL, TRUE, FALSE, NULL);
        gated.gate = CreateEventW(NULL, TRUE, FALSE, NULL);
        CHECK(gated.entered != NULL && gated.gate != NULL, "test events");

        ShellWorker worker = {0};
        CHECK(shell_worker_init(&worker, gated_executor, &gated), "worker init");
        ShellJob first = make_shell_job(SHELL_JOB_TRAY_ADD);
        CHECK(shell_worker_submit(&worker, &first), "running job queued");
        CHECK(WaitForSingleObject(gated.entered, 2000) == WAIT_OBJECT_0,
              "executor is running the first job");

        /* Queue two more while the worker is busy, then stop while it is still
           blocked in the executor: these two jobs were queued before the stop
           and must run before the join (regression: the loop used to break
           after the in-flight batch and drop them). */
        ShellJob second = make_shell_job(SHELL_JOB_TRAY_REMOVE);
        ShellJob third = make_shell_job(SHELL_JOB_OPEN_URL);
        StringCchCopyW(third.a, SHELL_TEXT_CAP, L"https://example.invalid/");
        CHECK(shell_worker_submit(&worker, &second), "second job queued");
        CHECK(shell_worker_submit(&worker, &third), "third job queued");
        CHECK(!shell_worker_stop(&worker, 10), "stop times out while the batch runs");

        SetEvent(gated.gate);
        CHECK(shell_worker_stop(&worker, 2000), "second stop joins");
        CHECK(gated.fake.count == 3, "jobs queued before the stop were drained");
        CloseHandle(gated.entered);
        CloseHandle(gated.gate);
    }

    TEST("Shell worker rejects submit when the queue is full");
    {
        ShellWorker worker = {0};
        FakeExecutor fake = {0};
        CHECK(shell_worker_init(&worker, fake_executor, &fake), "worker init");

        /* Hold the queue lock on this thread so the worker cannot drain while
           the queue fills; otherwise the overflow is a scheduling race. This
           is the same state as a worker stalled inside a slow executor. */
        EnterCriticalSection(&worker.cs);
        ShellJob job = make_shell_job(SHELL_JOB_OPEN_URL);
        StringCchCopyW(job.a, SHELL_TEXT_CAP, L"https://example.invalid/");
        int accepted = 0;
        for (int i = 0; i < SHELL_WORKER_QUEUE_CAP; i++)
            accepted += shell_worker_submit(&worker, &job) ? 1 : 0;
        CHECK(accepted == SHELL_WORKER_QUEUE_CAP, "a full queue accepts CAP jobs");
        CHECK(!shell_worker_submit(&worker, &job), "overflow rejected");
        LeaveCriticalSection(&worker.cs);

        CHECK(shell_worker_stop(&worker, 2000), "worker joined");
        CHECK(fake.count == SHELL_WORKER_QUEUE_CAP, "every queued job ran");
    }

    TEST("Shell worker stop timeout keeps resources");
    {
        HANDLE gate = CreateEventW(NULL, TRUE, FALSE, NULL);
        CHECK(gate != NULL, "blocking gate");
        ShellWorker worker = {0};
        CHECK(shell_worker_init(&worker, blocking_executor, gate), "worker init");
        ShellJob job = make_shell_job(SHELL_JOB_TRAY_ADD);
        CHECK(shell_worker_submit(&worker, &job), "job queued");

        CHECK(!shell_worker_stop(&worker, 10), "stop times out while executor blocks");
        CHECK(worker.started, "timed-out worker is still started");
        CHECK(worker.thread != NULL, "thread handle is kept");
        CHECK(worker.event != NULL, "event handle is kept");
        CHECK(worker.cs_ready, "critical section is kept");

        SetEvent(gate);
        CHECK(shell_worker_stop(&worker, 2000), "second stop joins");
        CHECK(!worker.started, "joined worker is not started");
        CHECK(worker.thread == NULL, "thread handle is released");
        CHECK(worker.event == NULL, "event handle is released");
        CHECK(!worker.cs_ready, "critical section is released");
        CloseHandle(gate);
    }

    TEST("Shell worker rejects submit after stop");
    {
        ShellWorker worker = {0};
        FakeExecutor fake = {0};
        CHECK(shell_worker_init(&worker, fake_executor, &fake), "worker init");
        CHECK(shell_worker_stop(&worker, 2000), "worker joined");

        ShellJob job = make_shell_job(SHELL_JOB_TRAY_ADD);
        CHECK(!shell_worker_submit(&worker, &job), "no submit after stop");
        CHECK(fake.count == 0, "rejected job never ran");
    }

    TEST("Integrity levels only allow equal or lower targets");
    CHECK(input_target_level_allowed(0x2000, 0x1000), "low target from medium");
    CHECK(input_target_level_allowed(0x2000, 0x2000), "equal target from medium");
    CHECK(!input_target_level_allowed(0x2000, 0x3000), "high target from medium");
    CHECK(!input_target_level_allowed(0, 0x2000), "unknown current level is unsafe");
    CHECK(!input_target_level_allowed(0x2000, 0), "unknown target level is unsafe");

    TEST("Target integrity cache expires after one second");
    input_target_set_clock(fake_target_now_ms);
    input_target_reset_cache();
    g_fake_target_now_ms = 1000;
    input_target_cache_store(4242, 0x2000, 1000);
    {
        DWORD level = 0;
        CHECK(input_target_cache_lookup(4242, 1999, &level) && level == 0x2000,
              "hit inside TTL");
        CHECK(!input_target_cache_lookup(4242, 2001, &level), "miss after TTL");
    }
    input_target_set_clock(NULL);
    input_target_reset_cache();

    TEST("Target integrity cache is keyed by pid");
    input_target_set_clock(fake_target_now_ms);
    input_target_reset_cache();
    g_fake_target_now_ms = 2000;
    input_target_cache_store(4242, 0x2000, 2000);
    input_target_cache_store(4343, 0x3000, 2000);
    {
        DWORD level = 0;
        CHECK(input_target_cache_lookup(4242, 2000, &level) && level == 0x2000,
              "4242 keeps its own level");
        CHECK(input_target_cache_lookup(4343, 2000, &level) && level == 0x3000,
              "4343 keeps its own level");
    }
    input_target_set_clock(NULL);
    input_target_reset_cache();

    TEST("Target integrity cache reset clears entries");
    input_target_set_clock(fake_target_now_ms);
    input_target_reset_cache();
    g_fake_target_now_ms = 3000;
    input_target_cache_store(4242, 0x2000, 3000);
    input_target_reset_cache();
    {
        DWORD level = 0;
        CHECK(!input_target_cache_lookup(4242, 3000, &level), "reset clears the entry");
    }
    input_target_set_clock(NULL);
    input_target_reset_cache();

    TEST("Unsafe target passes a long-press release");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    manager.can_inject_to_target = deny_injection;
    debounce_set_monitored(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_smart_drag(&manager, MOUSE_BUTTON_LEFT, true);
    debounce_set_threshold(&manager, MOUSE_BUTTON_LEFT, 50, 1, 200);
    {
        uint64_t t = 210000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "DOWN passes");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        CHECK(!debounce_process_event(&manager, &up), "long UP passes when injection is unsafe");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "state stays IDLE");
        CHECK(manager.inject_count == 0, "nothing queued");
    }

    TEST("Unsafe target passes a moved release");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    {
        uint64_t t = 211000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "DOWN passes");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 100000;
        up.x = 16;
        CHECK(!debounce_process_event(&manager, &up), "moved UP passes when injection is unsafe");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "state stays IDLE after moved release");
        CHECK(manager.inject_count == 0, "nothing queued after moved release");
    }

    TEST("Safe target still gets Smart Drag");
    debounce_reset_statistics(&manager);
    clear_queue(&manager);
    manager.can_inject_to_target = allow_injection;
    {
        uint64_t t = 212000000ULL;
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.timestamp = t;
        down.is_down = true;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&manager, &down), "DOWN passes");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = t + 300000;
        CHECK(debounce_process_event(&manager, &up), "safe long UP is held");
        CHECK(manager.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "safe target still enters CONFIRMING");
    }
    debounce_reset_statistics(&manager);
    clear_queue(&manager);

    TEST("Balloon keeps the v4 icon version");
    {
        TrayIconManager m;
        memset(&m, 0, sizeof(m));
        m.notify_data.cbSize = sizeof(NOTIFYICONDATA);
        m.notify_data.uVersion = NOTIFYICON_VERSION_4;
        m.notify_data.uFlags = NIF_ICON | NIF_TIP;
        m.shell_notify_icon = fake_shell_notify;
        m.added = true;
        g_last_nim = 0;

        tray_icon_show_balloon(&m, L"title", L"text", NIIF_INFO);

        CHECK(m.notify_data.uVersion == NOTIFYICON_VERSION_4,
              "balloon must not overwrite uVersion with the timeout");
        CHECK(g_last_nim == NIM_MODIFY, "balloon sends NIM_MODIFY");
    }

    TEST("Fake clock drives the deferred-release timer");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "fake clock init");
        m.use_test_time = true;
        m.test_time_us = 1000000;
        CHECK(debounce_get_timestamp(&m) == 1000000, "fake clock value is returned");
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 1000000 - 149000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING, "149ms stays held");
        m.test_time_us += 2000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "151ms queues the release and stays CONFIRMING");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "release marked queued");
        {
            DebounceInjectEntry batch[1];
            memset(batch, 0, sizeof(batch));
            batch[0].button = MOUSE_BUTTON_LEFT;
            batch[0].kind = DEBOUNCE_INJECT_PENDING_RELEASE;
            batch[0].release_serial = m.buttons[MOUSE_BUTTON_LEFT].releaseSerial;
            CHECK(m.inject_queue[0].release_serial ==
                      m.buttons[MOUSE_BUTTON_LEFT].releaseSerial,
                  "queued entry is stamped with the gate generation");
            debounce_complete_injection(&m, batch, 1, true);
        }
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "worker confirmation returns the button to IDLE");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "gate cleared by the confirmation");
        debounce_cleanup(&m);
    }

    TEST("Injection completion clears replay state");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "completion init");
        m.buttons[MOUSE_BUTTON_LEFT].replayInflight = true;
        DebounceInjectEntry batch[1];
        memset(batch, 0, sizeof(batch));
        batch[0].button = MOUSE_BUTTON_LEFT;
        batch[0].kind = DEBOUNCE_INJECT_REPLAY_END;
        debounce_complete_injection(&m, batch, 1, true);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].replayInflight, "replay inflight cleared");
        debounce_cleanup(&m);
    }

    TEST("Held release waits for the injector before returning to IDLE");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "gated release init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 5000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 5000000 - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "state stays CONFIRMING while the release is queued");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "release marked queued");
        CHECK(m.inject_count == 1, "exactly one release queued");
        debounce_check_deferred_releases(&m);
        CHECK(m.inject_count == 1, "a second timer tick does not enqueue again");
        DebounceInjectEntry batch[1];
        memset(batch, 0, sizeof(batch));
        batch[0].button = MOUSE_BUTTON_LEFT;
        batch[0].kind = DEBOUNCE_INJECT_PENDING_RELEASE;
        batch[0].release_serial = m.buttons[MOUSE_BUTTON_LEFT].releaseSerial;
        CHECK(m.inject_queue[0].release_serial == 1, "first release is generation 1");
        debounce_complete_injection(&m, batch, 1, true);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "worker confirmation ends the release");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "queued flag cleared");
        debounce_cleanup(&m);
    }

    TEST("A press during a queued release is replayed after it");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "ordered replay init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 6000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 6000000 - 151000;
        debounce_check_deferred_releases(&m);     /* queued: 1 item, release */
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.is_down = true;
        down.timestamp = m.test_time_us + 100000;
        CHECK(debounce_process_event(&m, &down), "the press is held, not passed through");
        CHECK(m.inject_count == 3, "release then replay up+down are queued in order");
        CHECK(m.inject_queue[0].kind == DEBOUNCE_INJECT_PENDING_RELEASE, "release first");
        CHECK(m.inject_queue[2].kind == DEBOUNCE_INJECT_REPLAY_END, "replay last");

        /* The worker confirms the release first. A press already owns the
           state, so the gate is cleared but PRESSED and the replay must be
           left alone (the spec's "only reset when still CONFIRMING" crux). */
        DebounceInjectEntry release[1];
        memset(release, 0, sizeof(release));
        release[0] = m.inject_queue[0];
        debounce_complete_injection(&m, release, 1, true);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "a new press keeps PRESSED after the release confirmation");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].replayInflight,
              "the replay stays in flight");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "the gate is cleared");

        /* Completing the replay batch only ends the replay. */
        DebounceInjectEntry replay[2];
        memset(replay, 0, sizeof(replay));
        replay[0] = m.inject_queue[1];
        replay[1] = m.inject_queue[2];
        debounce_complete_injection(&m, replay, 2, true);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].replayInflight,
              "replay completion clears the in-flight flag");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "the held press still owns the button");
        debounce_cleanup(&m);
    }

    TEST("A stale release confirmation cannot clear a newer gate");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "generation init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 9000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 9000000 - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "first gate queued");
        CHECK(m.inject_count == 1, "first release queued");
        DebounceInjectEntry stale;
        memset(&stale, 0, sizeof(stale));
        stale = m.inject_queue[0];
        CHECK(stale.kind == DEBOUNCE_INJECT_PENDING_RELEASE, "first entry is a release");
        CHECK(stale.release_serial == 1, "first gate is generation 1");

        /* The worker took the first release; its SendInput is still out when
           a forced reset (recovery after session unlock) cancels the gate. */
        clear_queue(&m);
        debounce_recover_from_lost_input(&m);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "recovery cancels the first gate");

        /* A new confirm window queues its own release while that SendInput is
           still outstanding. The cancel and the new queue both advance the
           generation, so the stale entry can no longer match. */
        m.test_time_us += 200000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = m.test_time_us - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "second gate queued");
        CHECK(m.inject_count >= 1 &&
              m.inject_queue[m.inject_count - 1].release_serial ==
                  m.buttons[MOUSE_BUTTON_LEFT].releaseSerial &&
              m.buttons[MOUSE_BUTTON_LEFT].releaseSerial != stale.release_serial,
              "the new gate has a newer generation");

        debounce_complete_injection(&m, &stale, 1, true);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "the stale confirmation leaves the new gate held");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "the stale confirmation leaves the state CONFIRMING");

        DebounceInjectEntry current;
        memset(&current, 0, sizeof(current));
        current = m.inject_queue[m.inject_count - 1];
        debounce_complete_injection(&m, &current, 1, true);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "the current confirmation clears the new gate");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "the current confirmation ends the new confirm");
        debounce_cleanup(&m);
    }

    TEST("Unconfirmed release trips the confirmation watchdog");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "watchdog init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 8000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueued = true;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueuedTime = 8000000 - 900000; /* 900ms ago */
        debounce_check_deferred_releases(&m);
        CHECK(m.inject_count == 0, "nothing re-sent before the watchdog window");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "gate still held");

        m.test_time_us += 200000; /* 1.1s after the release was queued */
        debounce_check_deferred_releases(&m);
        CHECK(m.inject_count == 1, "a replacement up is queued");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "watchdog ends the stalled confirm");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "watchdog clears the gate");
        debounce_cleanup(&m);
    }

    TEST("Forced resets clear the queued-release gate");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "gate cleanup init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 7000000;

        /* Reset session stats: the release is already queued, so no duplicate. */
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueued = true;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueuedTime = m.test_time_us;
        debounce_reset_statistics(&m);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "reset statistics clears the gate");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "reset statistics ends the confirm");
        CHECK(m.inject_count == 0, "reset statistics queues no duplicate release");

        /* Disabling a button: same. */
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueued = true;
        debounce_set_monitored(&m, MOUSE_BUTTON_LEFT, false);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "disable clears the gate");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "disable ends the confirm");
        CHECK(m.inject_count == 0, "disable queues no duplicate release");
        debounce_set_monitored(&m, MOUSE_BUTTON_LEFT, true);

        /* Turning Smart Drag off: same. */
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].releaseQueued = true;
        debounce_set_smart_drag(&m, MOUSE_BUTTON_LEFT, false);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "smart drag disable clears the gate");
        CHECK(m.inject_count == 0, "smart drag disable queues no duplicate release");
        m.test_time_us += 1000000;
        debounce_check_deferred_releases(&m); /* must not re-queue a second up */
        CHECK(m.inject_count == 0, "cleared gate is not re-queued by the timer");
        debounce_set_smart_drag(&m, MOUSE_BUTTON_LEFT, true);

        /* Shutdown flush: the direct ups cover the queued release. */
        m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued = true;
        m.send_input = stub_send_capture;
        captured_count = 0;
        debounce_flush_all_ups(&m);
        CHECK(captured_count == 5, "shutdown flush still sends one up per button");
        CHECK(!m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued, "shutdown flush clears the gate");
        m.send_input = NULL;

        /* Lost-input recovery: the recovery batch covers the queued release. */
        m.buttons[MOUSE_BUTTON_RIGHT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued = true;
        debounce_recover_from_lost_input(&m);
        CHECK(!m.buttons[MOUSE_BUTTON_RIGHT].releaseQueued &&
              m.buttons[MOUSE_BUTTON_RIGHT].state == BTN_STATE_IDLE,
              "lost-input recovery clears the gate and the state");
        debounce_cleanup(&m);
    }

    /* Task 9: an injected batch the OS refused dropped every event in it, so
       the target can be left holding a button whose release was swallowed.
       The failure path queues exactly one compensating UP and resets the
       button. The batch must present the generation Task 8 stamped on the
       gate, or the completion is stale and does nothing. */
    TEST("A failed injection compensates the swallowed release");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "compensation init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 7000000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 7000000 - 151000;
        debounce_check_deferred_releases(&m);     /* queue the release */
        m.inject_count = 0;                       /* the worker took the batch */
        DebounceInjectEntry batch[1];
        memset(batch, 0, sizeof(batch));
        batch[0].button = MOUSE_BUTTON_LEFT;
        batch[0].kind = DEBOUNCE_INJECT_PENDING_RELEASE;
        batch[0].release_serial = m.buttons[MOUSE_BUTTON_LEFT].releaseSerial;
        debounce_complete_injection(&m, batch, 1, false);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE, "button reset after failure");
        CHECK(m.inject_count == 1 && m.inject_queue[0].kind == DEBOUNCE_INJECT_NORMAL,
              "one compensating UP is queued");
        CHECK(m.inject_count == 1 &&
              m.inject_queue[0].input.mi.dwFlags == MOUSEEVENTF_LEFTUP,
              "the compensation is an UP for the failed button");
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "the failed gate is cleared");
        /* The same failed batch cannot compensate twice: the gate is spent and
           the generation already moved on. */
        debounce_complete_injection(&m, batch, 1, false);
        CHECK(m.inject_count == 1, "the failed batch is compensated only once");
        debounce_cleanup(&m);
    }

    TEST("A stale failed release cannot clear a newer gate");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "stale failure init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 9500000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 9500000 - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "first gate queued");
        CHECK(m.inject_count == 1, "first release queued");
        DebounceInjectEntry stale;
        memset(&stale, 0, sizeof(stale));
        stale = m.inject_queue[0];
        CHECK(stale.release_serial == 1, "first gate is generation 1");

        /* The worker took the batch and its SendInput is still out when a
           forced reset (session-unlock recovery) aborts the gate. */
        clear_queue(&m);
        debounce_recover_from_lost_input(&m);
        clear_queue(&m); /* the worker takes the recovery batch too */

        /* A new confirm window queues its own release while that SendInput is
           still outstanding, so it carries a newer generation. */
        m.test_time_us += 200000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = m.test_time_us - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued, "second gate queued");
        CHECK(m.inject_count == 1, "new release queued");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseSerial != stale.release_serial,
              "the new gate has a newer generation");

        debounce_complete_injection(&m, &stale, 1, false);
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "the stale failure leaves the new gate held");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "the stale failure leaves the new confirm window");
        CHECK(m.inject_count == 1, "the stale failure queues no compensating UP");

        /* The send path must be just as stale-safe: a refused stale batch
           leaves the newer gate and the state alone and queues nothing. */
        m.send_input = stub_send_fail;
        CHECK(!debounce_inject_events(&m, &stale, 1), "the stale batch send fails");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "the stale failed batch leaves the new gate held");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "the stale failed batch leaves the new confirm window");
        CHECK(m.inject_count == 1, "the stale failed batch queues no compensating UP");
        m.send_input = NULL;

        /* The current gate failing does compensate and resets the button. */
        DebounceInjectEntry current;
        memset(&current, 0, sizeof(current));
        current = m.inject_queue[0];
        debounce_complete_injection(&m, &current, 1, false);
        CHECK(!m.buttons[MOUSE_BUTTON_LEFT].releaseQueued,
              "the current failure clears the gate");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "the current failure resets the button");
        CHECK(m.inject_count == 2 && m.inject_queue[1].kind == DEBOUNCE_INJECT_NORMAL,
              "the current failure queues one compensating UP");
        debounce_cleanup(&m);
    }

    /* The worker calls the send path and then the completion path with the
       same batch. A failure must compensate once, not once per path, and a
       compensation that itself fails must not compensate again: SendInput
       stays refused while an elevated window is foreground. */
    TEST("A failed worker batch is compensated exactly once");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "worker failure init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 7500000;
        m.buttons[MOUSE_BUTTON_LEFT].state = BTN_STATE_CONFIRMING;
        m.buttons[MOUSE_BUTTON_LEFT].confirmStartTime = 7500000 - 151000;
        debounce_check_deferred_releases(&m);
        CHECK(m.inject_count == 1, "release queued");
        CHECK(m.inject_queue[0].kind == DEBOUNCE_INJECT_PENDING_RELEASE,
              "queued entry is the gated release");

        DebounceInjectEntry batch[1];
        memset(batch, 0, sizeof(batch));
        batch[0] = m.inject_queue[0];
        m.inject_count = 0; /* the worker drains the whole queue */
        m.send_input = stub_send_fail;
        CHECK(!debounce_inject_events(&m, batch, 1), "the worker's send fails");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "the failed send resets the button");
        CHECK(m.inject_count == 1 && m.inject_queue[0].kind == DEBOUNCE_INJECT_NORMAL,
              "the failed send queues one compensating UP");
        debounce_complete_injection(&m, batch, 1, false);
        CHECK(m.inject_count == 1, "the completion adds no second UP");

        DebounceInjectEntry compensation[1];
        memset(compensation, 0, sizeof(compensation));
        compensation[0] = m.inject_queue[0];
        m.inject_count = 0; /* the worker drains the compensation */
        CHECK(!debounce_inject_events(&m, compensation, 1),
              "the compensation send fails too");
        CHECK(m.inject_count == 0, "a failed compensation is not queued again");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_IDLE,
              "the button stays reset after the failed compensation");
        m.send_input = NULL;
        debounce_cleanup(&m);
    }

    /* Characterization: the wheel filter compares direction, not magnitude,
       and only inside the wheel threshold (default 30 ms). */
    TEST("Wheel reversal inside the threshold is filtered");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "wheel reversal init");
        uint64_t t = 5000000ULL; /* 5 s of uptime, far from the zeroed baseline */
        MouseEvent wheel = {0};
        wheel.button = MOUSE_BUTTON_WHEEL;
        wheel.data = 120;

        wheel.timestamp = t;
        CHECK(!debounce_process_event(&m, &wheel), "first +120 passes with no direction baseline");

        wheel.timestamp = t + 10000; /* 10 ms later, same direction */
        CHECK(!debounce_process_event(&m, &wheel), "same-direction +120 inside the threshold passes");

        wheel.data = -120;
        wheel.timestamp = t + 30000; /* 20 ms after the previous notch: reversal */
        CHECK(debounce_process_event(&m, &wheel), "-120 reversal 20 ms later is filtered");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 1, "the filtered reversal counts one block");

        wheel.timestamp = t + 230000; /* 200 ms after the filtered reversal */
        CHECK(!debounce_process_event(&m, &wheel), "the -120 passes once 200 ms have elapsed");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 1, "a passing notch counts no block");

        wheel.data = 120;
        wheel.timestamp = t + 430000; /* reversal, but 200 ms after the last notch */
        CHECK(!debounce_process_event(&m, &wheel), "a reversal outside the threshold passes");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 1, "still one block in total");
        debounce_cleanup(&m);
    }

    /* Discovery #10: a reversal inside the threshold can be a glitch, but the
       next notch in the new direction is deliberate. Block the first reversal
       once, then let the wheel follow the user instead of eating the whole
       gesture. A step back to the original direction passes as well. */
    TEST("Wheel reversal is blocked once, then a return step passes");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "wheel latch init");
        clear_queue(&m);
        m.use_test_time = true;
        debounce_set_monitored(&m, MOUSE_BUTTON_WHEEL, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_WHEEL, 30, 1, 200);
        m.test_time_us = 1000000;

        MouseEvent plus = {0};
        plus.button = MOUSE_BUTTON_WHEEL;
        plus.data = 120;
        plus.is_down = false;
        plus.timestamp = m.test_time_us;
        CHECK(!debounce_process_event(&m, &plus), "+120 passes");

        MouseEvent minus = plus;
        minus.data = -120;
        minus.timestamp = m.test_time_us + 10000;
        CHECK(debounce_process_event(&m, &minus), "-120 is filtered");

        MouseEvent back = plus;
        back.timestamp = m.test_time_us + 20000;
        CHECK(!debounce_process_event(&m, &back), "return to +120 passes");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 1,
              "only the reversal is counted");
        debounce_cleanup(&m);
    }

    TEST("Consecutive reverse wheel steps pass after one block");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "wheel latch init");
        clear_queue(&m);
        m.use_test_time = true;
        debounce_set_monitored(&m, MOUSE_BUTTON_WHEEL, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_WHEEL, 30, 1, 200);
        m.test_time_us = 1000000;

        MouseEvent plus = {0};
        plus.button = MOUSE_BUTTON_WHEEL;
        plus.data = 120;
        plus.is_down = false;
        plus.timestamp = m.test_time_us;
        CHECK(!debounce_process_event(&m, &plus), "+120 passes");

        MouseEvent minus = plus;
        minus.data = -120;
        minus.timestamp = m.test_time_us + 10000;
        CHECK(debounce_process_event(&m, &minus), "-120 is filtered once");

        MouseEvent again = minus;
        again.timestamp = m.test_time_us + 20000;
        CHECK(!debounce_process_event(&m, &again), "the next -120 passes");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 1,
              "the second reverse step is not counted as a block");
        debounce_cleanup(&m);
    }

    TEST("Wheel zero delta passes");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "wheel zero init");
        MouseEvent wheel = {0};
        wheel.button = MOUSE_BUTTON_WHEEL;
        wheel.timestamp = 5000000;
        wheel.data = 0;
        CHECK(!debounce_process_event(&m, &wheel), "a zero delta passes");
        CHECK(m.buttons[MOUSE_BUTTON_WHEEL].wheelDirection == 0, "a zero delta records no direction baseline");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 0, "a zero delta counts no block");
        debounce_cleanup(&m);
    }

    /* Side buttons default to a 50 ms threshold and have no Smart Drag, so a
       bounce pair is the plain BLOCKED path: both edges swallowed, one block. */
    TEST("X1/X2 bounce is filtered");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "side-button init");
        MouseButton side_buttons[2] = {MOUSE_BUTTON_X1, MOUSE_BUTTON_X2};
        for (int i = 0; i < 2; i++)
        {
            MouseButton button = side_buttons[i];
            char msg[128];
            uint64_t t = (uint64_t)(i + 1) * 5000000ULL;

            MouseEvent down = {0};
            down.button = button;
            down.timestamp = t;
            down.is_down = true;
            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s first DOWN passes", debounce_get_button_name(button));
            CHECK(!debounce_process_event(&m, &down), msg);

            MouseEvent up = down;
            up.is_down = false;
            up.timestamp = t + 20000; /* 20 ms click */
            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s UP passes", debounce_get_button_name(button));
            CHECK(!debounce_process_event(&m, &up), msg);

            MouseEvent bounce_down = down;
            bounce_down.timestamp = t + 40000; /* 20 ms after the UP, inside 50 ms */
            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s bounce DOWN is filtered", debounce_get_button_name(button));
            CHECK(debounce_process_event(&m, &bounce_down), msg);

            MouseEvent bounce_up = up;
            bounce_up.timestamp = t + 60000;
            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s bounce UP is filtered", debounce_get_button_name(button));
            CHECK(debounce_process_event(&m, &bounce_up), msg);

            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s bounce counts one block", debounce_get_button_name(button));
            CHECK(debounce_get_button_blocks(&m, button) == 1, msg);

            StringCchPrintfA(msg, ARRAYSIZE(msg), "%s is IDLE after the bounce", debounce_get_button_name(button));
            CHECK(m.buttons[button].state == BTN_STATE_IDLE, msg);
        }
        debounce_cleanup(&m);
    }

    /* MouseFix's own replays and the harness's synthetic input carry
       LLMHF_INJECTED, so nothing injected may re-enter the filter. */
    TEST("Injected events are not filtered or counted");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "injected init");
        MouseEvent physical_down = {0};
        physical_down.button = MOUSE_BUTTON_LEFT;
        physical_down.is_down = true;
        physical_down.timestamp = 5000000;
        CHECK(!debounce_process_event(&m, &physical_down), "physical DOWN passes");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "physical DOWN enters PRESSED");
        uint32_t blocks_before = debounce_get_button_blocks(&m, MOUSE_BUTTON_LEFT);

        MouseEvent injected_up = physical_down;
        injected_up.is_down = false;
        injected_up.timestamp = 6000000;
        injected_up.is_injected = true;
        CHECK(!debounce_process_event(&m, &injected_up), "injected UP returns false");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "injected UP leaves the state unchanged");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_LEFT) == blocks_before, "injected UP counts no block");

        MouseEvent injected_down = physical_down;
        injected_down.timestamp = 6000000;
        injected_down.is_injected = true;
        CHECK(!debounce_process_event(&m, &injected_down), "injected DOWN returns false");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED, "injected DOWN leaves the state unchanged");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_LEFT) == blocks_before, "injected DOWN counts no block");

        MouseEvent wheel = {0};
        wheel.button = MOUSE_BUTTON_WHEEL;
        wheel.data = 120;
        wheel.timestamp = 5000000;
        CHECK(!debounce_process_event(&m, &wheel), "physical wheel +120 passes");
        MouseEvent injected_wheel = wheel;
        injected_wheel.data = -120;
        injected_wheel.timestamp = 5010000; /* 10 ms later: a physical reversal would be filtered */
        injected_wheel.is_injected = true;
        CHECK(!debounce_process_event(&m, &injected_wheel), "injected wheel reversal returns false");
        CHECK(m.buttons[MOUSE_BUTTON_WHEEL].wheelDirection == 1, "injected wheel leaves the direction baseline");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_WHEEL) == 0, "injected wheel counts no block");
        debounce_cleanup(&m);
    }

    /* Spec 6.1: every blocked event is attributed to exactly one protection
       type, so the three type counters, the total and the per-button sum stay
       equal over a mixed gesture. */
    TEST("Blocked events are counted per protection type");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "type count init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 1000000;
        m.can_inject_to_target = allow_injection;
        debounce_set_monitored(&m, MOUSE_BUTTON_LEFT, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_LEFT, 50, 1, 200);
        debounce_set_monitored(&m, MOUSE_BUTTON_WHEEL, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_WHEEL, 30, 1, 200);
        debounce_set_smart_drag(&m, MOUSE_BUTTON_LEFT, true);

        uint32_t sum;
        int i;

        /* One rapid double click: the second DOWN inside the threshold is a
           bounce and is attributed to BOUNCE. */
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.is_down = true;
        down.timestamp = m.test_time_us;
        down.x = 100;
        down.y = 100;
        CHECK(!debounce_process_event(&m, &down), "click DOWN passes");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = m.test_time_us + 60000; /* 60ms click */
        CHECK(!debounce_process_event(&m, &up), "click UP passes");

        MouseEvent bounce_down = down;
        bounce_down.timestamp = m.test_time_us + 80000; /* 20ms after the UP */
        CHECK(debounce_process_event(&m, &bounce_down), "bounce DOWN is filtered");

        MouseEvent bounce_up = up;
        bounce_up.timestamp = m.test_time_us + 140000;
        CHECK(debounce_process_event(&m, &bounce_up), "bounce UP is filtered");

        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 1,
              "the bounce pair counts one BOUNCE block");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) == 0,
              "the bounce pair counts no DRAG block");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 0,
              "the bounce pair counts no WHEEL block");
        CHECK(debounce_get_total_blocks(&m) == 1, "one block after the bounce");

        /* One reversed wheel notch inside the wheel threshold: WHEEL. */
        MouseEvent wheel_plus = {0};
        wheel_plus.button = MOUSE_BUTTON_WHEEL;
        wheel_plus.data = 120;
        wheel_plus.timestamp = m.test_time_us + 1000000;
        CHECK(!debounce_process_event(&m, &wheel_plus), "first wheel notch passes");

        MouseEvent wheel_minus = wheel_plus;
        wheel_minus.data = -120;
        wheel_minus.timestamp = m.test_time_us + 1010000; /* 10ms later */
        CHECK(debounce_process_event(&m, &wheel_minus), "reversed wheel notch is filtered");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 1,
              "the reversed notch counts one WHEEL block");
        CHECK(debounce_get_total_blocks(&m) == 2, "two blocks after the wheel reversal");

        /* One Smart Drag catch of a held release: entering CONFIRMING is
           itself a blocked release and is attributed to DRAG. */
        MouseEvent drag_down = {0};
        drag_down.button = MOUSE_BUTTON_LEFT;
        drag_down.is_down = true;
        drag_down.timestamp = m.test_time_us + 2000000;
        drag_down.x = 100;
        drag_down.y = 100;
        CHECK(!debounce_process_event(&m, &drag_down), "drag DOWN passes");

        MouseEvent drag_up = drag_down;
        drag_up.is_down = false;
        drag_up.timestamp = m.test_time_us + 2300000; /* 300ms hold */
        CHECK(debounce_process_event(&m, &drag_up), "held release is caught by Smart Drag");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_CONFIRMING,
              "the caught release enters CONFIRMING");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) == 1,
              "the caught release counts one DRAG block");

        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 1, "bounce count still one");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) == 1, "drag count is one");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 1, "wheel count is one");
        CHECK(debounce_get_total_blocks(&m) == 3, "the mixed gesture counts three blocks");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) +
                  debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) +
                  debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) ==
              debounce_get_total_blocks(&m),
              "type counters sum to the total");

        sum = 0;
        for (i = 0; i < MOUSE_BUTTON_COUNT; i++)
            sum += debounce_get_button_blocks(&m, (MouseButton)i);
        CHECK(sum == debounce_get_total_blocks(&m), "per-button sum equals the total");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_TYPE_COUNT) == 0,
              "an out-of-range type reads zero");
        debounce_cleanup(&m);
    }

    /* Spec 6.1: the reset clears the type counters together with the existing
       per-button and total counters, and does not touch cumulative history
       (which lives outside the debouncer). */
    TEST("Reset statistics clears the type counters");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "type reset init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 2000000;
        m.can_inject_to_target = allow_injection;
        debounce_set_monitored(&m, MOUSE_BUTTON_LEFT, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_LEFT, 50, 1, 200);
        debounce_set_monitored(&m, MOUSE_BUTTON_WHEEL, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_WHEEL, 30, 1, 200);
        debounce_set_smart_drag(&m, MOUSE_BUTTON_LEFT, true);

        /* Make one BOUNCE and one WHEEL block, then reset. */
        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.is_down = true;
        down.timestamp = m.test_time_us;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&m, &down), "click DOWN passes");
        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = m.test_time_us + 60000;
        CHECK(!debounce_process_event(&m, &up), "click UP passes");
        MouseEvent bounce = down;
        bounce.timestamp = m.test_time_us + 80000;
        CHECK(debounce_process_event(&m, &bounce), "bounce DOWN is filtered");

        MouseEvent bounce_up = up;
        bounce_up.timestamp = m.test_time_us + 140000;
        CHECK(debounce_process_event(&m, &bounce_up), "bounce UP is filtered");

        MouseEvent wheel_plus = {0};
        wheel_plus.button = MOUSE_BUTTON_WHEEL;
        wheel_plus.data = 120;
        wheel_plus.timestamp = m.test_time_us + 1000000;
        CHECK(!debounce_process_event(&m, &wheel_plus), "first wheel notch passes");
        MouseEvent wheel_minus = wheel_plus;
        wheel_minus.data = -120;
        wheel_minus.timestamp = m.test_time_us + 1010000;
        CHECK(debounce_process_event(&m, &wheel_minus), "reversed wheel notch is filtered");

        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 1 &&
              debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 1 &&
              debounce_get_total_blocks(&m) == 2,
              "two blocks of two types before the reset");

        debounce_reset_statistics(&m);
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 0 &&
              debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) == 0 &&
              debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 0,
              "reset clears every type counter");
        CHECK(debounce_get_total_blocks(&m) == 0, "reset clears the total");
        uint32_t sum = 0;
        for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
            sum += debounce_get_button_blocks(&m, (MouseButton)i);
        CHECK(sum == 0, "reset clears the per-button counters");

        /* A later DRAG block increments only DRAG and the total: nothing else
           corrupts the counters after a reset. */
        MouseEvent drag_down = {0};
        drag_down.button = MOUSE_BUTTON_LEFT;
        drag_down.is_down = true;
        drag_down.timestamp = m.test_time_us + 3000000;
        drag_down.x = 10;
        drag_down.y = 10;
        CHECK(!debounce_process_event(&m, &drag_down), "drag DOWN passes");
        MouseEvent drag_up = drag_down;
        drag_up.is_down = false;
        drag_up.timestamp = m.test_time_us + 3300000; /* 300ms hold */
        CHECK(debounce_process_event(&m, &drag_up), "held release is caught by Smart Drag");

        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_DRAG) == 1,
              "the post-reset drag counts one DRAG block");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 0 &&
              debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_WHEEL) == 0,
              "the post-reset drag leaves the other types at zero");
        CHECK(debounce_get_total_blocks(&m) == 1, "the post-reset drag counts one block");
        sum = 0;
        for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
            sum += debounce_get_button_blocks(&m, (MouseButton)i);
        CHECK(sum == debounce_get_total_blocks(&m),
              "the invariant still holds after a reset");
        debounce_cleanup(&m);
    }

    /* Controller ruling R2: a duplicate DOWN while PRESSED is the same
       physical press reported again, so it is swallowed and counted as a
       BOUNCE block to keep the type counters summing to the total. */
    TEST("A duplicate DOWN counts as a BOUNCE block");
    {
        DebounceManager m;
        CHECK(debounce_init(&m), "duplicate count init");
        clear_queue(&m);
        m.use_test_time = true;
        m.test_time_us = 3000000;
        debounce_set_monitored(&m, MOUSE_BUTTON_LEFT, true);
        debounce_set_threshold(&m, MOUSE_BUTTON_LEFT, 50, 1, 200);

        MouseEvent down = {0};
        down.button = MOUSE_BUTTON_LEFT;
        down.is_down = true;
        down.timestamp = m.test_time_us;
        down.x = 10;
        down.y = 10;
        CHECK(!debounce_process_event(&m, &down), "first DOWN passes");
        CHECK(m.buttons[MOUSE_BUTTON_LEFT].state == BTN_STATE_PRESSED,
              "first DOWN enters PRESSED");

        MouseEvent dup = down;
        dup.timestamp = m.test_time_us + 200;
        CHECK(debounce_process_event(&m, &dup), "duplicate DOWN is swallowed");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 1,
              "the duplicate DOWN counts one BOUNCE block");
        CHECK(debounce_get_total_blocks(&m) == 1, "the duplicate DOWN counts one block");
        CHECK(debounce_get_button_blocks(&m, MOUSE_BUTTON_LEFT) == 1,
              "the duplicate DOWN is counted on its button");

        MouseEvent up = down;
        up.is_down = false;
        up.timestamp = m.test_time_us + 50000;
        CHECK(!debounce_process_event(&m, &up), "real UP passes");
        CHECK(debounce_get_total_blocks(&m) == 1, "the real UP adds no block");
        CHECK(debounce_get_type_blocks(&m, DEBOUNCE_BLOCK_BOUNCE) == 1,
              "the real UP adds no BOUNCE block");
        debounce_cleanup(&m);
    }

    TEST("Mouse hook maps Windows messages to buttons");
    {
        MSLLHOOKSTRUCT hook_data;
        memset(&hook_data, 0, sizeof(hook_data));

        CHECK(mouse_hook_get_button(WM_LBUTTONDOWN, &hook_data) == MOUSE_BUTTON_LEFT,
              "WM_LBUTTONDOWN maps to LEFT");
        CHECK(mouse_hook_get_button(WM_LBUTTONUP, &hook_data) == MOUSE_BUTTON_LEFT,
              "WM_LBUTTONUP maps to LEFT");
        CHECK(mouse_hook_get_button(WM_RBUTTONDOWN, &hook_data) == MOUSE_BUTTON_RIGHT,
              "WM_RBUTTONDOWN maps to RIGHT");
        CHECK(mouse_hook_get_button(WM_MBUTTONUP, &hook_data) == MOUSE_BUTTON_MIDDLE,
              "WM_MBUTTONUP maps to MIDDLE");

        hook_data.mouseData = (DWORD)XBUTTON1 << 16;
        CHECK(mouse_hook_get_button(WM_XBUTTONDOWN, &hook_data) == MOUSE_BUTTON_X1,
              "WM_XBUTTONDOWN with XBUTTON1 maps to X1");
        hook_data.mouseData = (DWORD)XBUTTON2 << 16;
        CHECK(mouse_hook_get_button(WM_XBUTTONDOWN, &hook_data) == MOUSE_BUTTON_X2,
              "WM_XBUTTONDOWN with XBUTTON2 maps to X2");

        CHECK(mouse_hook_get_button(WM_MOUSEWHEEL, &hook_data) == MOUSE_BUTTON_WHEEL,
              "WM_MOUSEWHEEL maps to WHEEL");
        CHECK(mouse_hook_get_button(WM_MOUSEMOVE, &hook_data) == MOUSE_BUTTON_UNKNOWN,
              "WM_MOUSEMOVE maps to UNKNOWN");

        CHECK(mouse_hook_is_button_down(WM_LBUTTONDOWN), "a DOWN message reads as button-down");
        CHECK(!mouse_hook_is_button_down(WM_LBUTTONUP), "a UP message is not button-down");
        CHECK(!mouse_hook_is_button_down(WM_XBUTTONUP), "an X-button UP is not button-down");
        CHECK(!mouse_hook_is_button_down(WM_MOUSEWHEEL), "a wheel message is not button-down");
    }

    /* Summary */
    printf("\n================================================\n");
    printf("Result: %d/%d checks passed in %d tests", pass_count, check_count, test_count);
    if (fail_count > 0)
        printf(" (%d failed)", fail_count);
    printf("\n================================================\n");

    debounce_cleanup(&manager);
    return fail_count > 0 ? 1 : 0;
}
