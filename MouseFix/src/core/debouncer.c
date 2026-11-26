#include "debouncer.h"
#include <string.h>

/*
 * Per-button state machine: bounce filtering plus Smart Drag.
 *
 *   IDLE --down--> PRESSED --up (short, no move)--> IDLE
 *     |               |
 *     |               | up after >200 ms hold or >5 px move, Smart Drag on
 *     |               v
 *     |          CONFIRMING --150 ms--> IDLE (release injected)
 *     |
 *     | down within threshold after an up
 *     v
 *   BLOCKED --up--> IDLE
 *
 * A down that arrives while PRESSED is the same physical press reported
 * again. Precision touchpads do this; it is swallowed, but the state stays
 * PRESSED so the real up still reaches the application.
 */

#define SMART_DRAG_HOLD_THRESHOLD_MS  200
/* 1.0.4 shipped 150ms/5px. The 1.0.8 working tree had 50ms/12px. The 1.0.9
   review put 150ms/5px back to match the public docs, but the right value
   needs a real-device trace; see docs/mousefix-1.0.9-test-plan.md. */
#define SMART_DRAG_DIST_THRESHOLD_SQ  25   /* 5px */
#define SMART_DRAG_CONFIRM_TIMEOUT_MS 150

/* Unit tests link this file without a desktop; they must not inject input. */
#ifndef MOUSEFIX_TESTING
#define MOUSEFIX_TESTING 0
#endif

static const uint32_t default_thresholds[MOUSE_BUTTON_COUNT] = DEBOUNCE_DEFAULT_THRESHOLDS;

const DebouncePreset DEBOUNCE_PRESETS[DEBOUNCE_PRESET_COUNT] = {
    DEBOUNCE_DEFAULT_THRESHOLDS,
    {60, 60, 60, 60, 60, 35},
    {40, 40, 40, 40, 40, 20},
};

/* QPC ticks to microseconds without overflowing on a long uptime. At 10 MHz,
   ticks * 1e6 overflows around day 10; splitting off the seconds keeps it safe. */
static uint64_t qpc_to_us(uint64_t ticks, uint64_t frequency)
{
    if (frequency == 0)
        return 0;
    return (ticks / frequency) * 1000000ULL + (ticks % frequency) * 1000000ULL / frequency;
}

uint64_t debounce_get_timestamp(DebounceManager *manager)
{
    if (manager && manager->qpc_available)
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return qpc_to_us((uint64_t)now.QuadPart, (uint64_t)manager->qpc_frequency);
    }
    return GetTickCount64() * 1000;
}

static uint64_t timestamp_to_ms(uint64_t timestamp)
{
    return timestamp / 1000;
}

/* Fill an INPUT for a mouse event MouseFix injects. Every injected event
   carries the magic tag so harnesses can tell a replay from their own
   synthetic input. */
static void fill_mouse_input(INPUT *input, DWORD flags, DWORD mouse_data)
{
    memset(input, 0, sizeof(*input));
    input->type = INPUT_MOUSE;
    input->mi.dwFlags = flags;
    input->mi.mouseData = mouse_data;
    input->mi.dwExtraInfo = MOUSEFIX_INJECT_MAGIC;
}

/* Fill an INPUT for releasing one button. Returns false for wheel. */
static bool get_button_up(MouseButton button, DWORD *flags, DWORD *mouse_data)
{
    *flags = 0;
    *mouse_data = 0;
    switch (button)
    {
    case MOUSE_BUTTON_LEFT:
        *flags = MOUSEEVENTF_LEFTUP;
        return true;
    case MOUSE_BUTTON_RIGHT:
        *flags = MOUSEEVENTF_RIGHTUP;
        return true;
    case MOUSE_BUTTON_MIDDLE:
        *flags = MOUSEEVENTF_MIDDLEUP;
        return true;
    case MOUSE_BUTTON_X1:
        *flags = MOUSEEVENTF_XUP;
        *mouse_data = XBUTTON1;
        return true;
    case MOUSE_BUTTON_X2:
        *flags = MOUSEEVENTF_XUP;
        *mouse_data = XBUTTON2;
        return true;
    default:
        return false;
    }
}

/* Same for pressing one button. */
static bool get_button_down(MouseButton button, DWORD *flags, DWORD *mouse_data)
{
    *flags = 0;
    *mouse_data = 0;
    switch (button)
    {
    case MOUSE_BUTTON_LEFT:
        *flags = MOUSEEVENTF_LEFTDOWN;
        return true;
    case MOUSE_BUTTON_RIGHT:
        *flags = MOUSEEVENTF_RIGHTDOWN;
        return true;
    case MOUSE_BUTTON_MIDDLE:
        *flags = MOUSEEVENTF_MIDDLEDOWN;
        return true;
    case MOUSE_BUTTON_X1:
        *flags = MOUSEEVENTF_XDOWN;
        *mouse_data = XBUTTON1;
        return true;
    case MOUSE_BUTTON_X2:
        *flags = MOUSEEVENTF_XDOWN;
        *mouse_data = XBUTTON2;
        return true;
    default:
        return false;
    }
}

/* Take a held-back release for one button. Called with manager->cs held.
   Returns true when an INPUT was filled; the caller owns sending it. */
static bool take_pending_release_locked(DebounceManager *manager, MouseButton button, INPUT *input)
{
    ButtonDebounceData *data = &manager->buttons[button];
    if (data->state != BTN_STATE_CONFIRMING)
        return false;

    data->state = BTN_STATE_IDLE;
    data->releaseWasDrag = false;

    DWORD flags, mouse_data;
    if (!get_button_up(button, &flags, &mouse_data))
        return false;

    fill_mouse_input(input, flags, mouse_data);
    return true;
}

/* Take a gated physical release. Called with manager->cs held. The replay
   batch is already queued ahead of this up, so enqueueing the up now keeps
   the order. */
static bool take_gated_release_locked(DebounceManager *manager, MouseButton button, INPUT *input)
{
    ButtonDebounceData *data = &manager->buttons[button];
    if (!data->upGated)
        return false;

    data->upGated = false;
    data->replayInflight = false;
    data->state = BTN_STATE_IDLE;
    data->releaseWasDrag = false;

    DWORD flags, mouse_data;
    if (!get_button_up(button, &flags, &mouse_data))
        return false;
    fill_mouse_input(input, flags, mouse_data);
    return true;
}

/* Injection worker. SendInput is only ever called here (or via the shutdown
   flush, once the hook is off), because calling it from inside the low-level
   hook callback blocks the input queue and freezes the mouse until the
   process dies. */
static DWORD WINAPI debounce_injection_thread(LPVOID param)
{
    DebounceManager *manager = (DebounceManager *)param;

    for (;;)
    {
        WaitForSingleObject(manager->inject_event, INFINITE);
        if (manager->inject_stop)
            break;

        DebounceInjectEntry batch[DEBOUNCE_INJECT_QUEUE_CAP];
        int count;

        EnterCriticalSection(&manager->inject_cs);
        count = manager->inject_count;
        if (count > 0)
            memcpy(batch, manager->inject_queue, (size_t)count * sizeof(DebounceInjectEntry));
        manager->inject_count = 0;
        LeaveCriticalSection(&manager->inject_cs);

        if (count > 0)
        {
            INPUT inputs[DEBOUNCE_INJECT_QUEUE_CAP];
            MouseButton buttons[DEBOUNCE_INJECT_QUEUE_CAP];
            for (int i = 0; i < count; i++)
            {
                inputs[i] = batch[i].input;
                buttons[i] = batch[i].button;
            }
            bool ok = debounce_inject_events(manager, inputs, buttons, count);

            /* The replay is on the wire now, so a physical up that was held
               back may finally go out. A failed send means the target never
               saw the replayed press, so a later up would be an orphan and
               the field is cleared instead. */
            EnterCriticalSection(&manager->cs);
            for (int i = 0; i < count; i++)
            {
                if (batch[i].completes_replay)
                {
                    manager->buttons[batch[i].button].replayInflight = false;
                    if (!ok)
                    {
                        manager->buttons[batch[i].button].upGated = false;
                        manager->buttons[batch[i].button].state = BTN_STATE_IDLE;
                        manager->buttons[batch[i].button].releaseWasDrag = false;
                    }
                }
            }
            LeaveCriticalSection(&manager->cs);
        }
    }

    return 0;
}

/* Send one batch and, if the injection is refused (UIPI blocks a foreground
   elevated window, or SendInput simply fails), reset the affected buttons to
   IDLE. The OS never saw the events, so leaving a stale PRESSED or CONFIRMING
   state behind would make the software disagree with reality. */
bool debounce_inject_events(DebounceManager *manager, const INPUT *inputs, const MouseButton *buttons, int count)
{
    if (!manager || !inputs || count <= 0)
        return false;

    UINT sent = manager->send_input
        ? manager->send_input((UINT)count, (LPINPUT)inputs, sizeof(INPUT))
        : SendInput((UINT)count, (LPINPUT)inputs, sizeof(INPUT));

    bool ok = (sent == (UINT)count);
    if (!ok)
    {
        EnterCriticalSection(&manager->cs);
        for (int i = 0; i < count; i++)
        {
            if (buttons && buttons[i] >= 0 && buttons[i] < MOUSE_BUTTON_COUNT)
            {
                manager->buttons[buttons[i]].state = BTN_STATE_IDLE;
                manager->buttons[buttons[i]].releaseWasDrag = false;
                manager->buttons[buttons[i]].replayInflight = false;
                manager->buttons[buttons[i]].upGated = false;
            }
        }
        LeaveCriticalSection(&manager->cs);
    }
    return ok;
}

/* Queue injected events; one SendInput call per batch keeps their order. */
static void debounce_enqueue_inputs(DebounceManager *manager, const INPUT *inputs, const MouseButton *buttons, int count)
{
    if (!manager || count <= 0)
        return;

    /* The unit tests have no worker thread; they read the queue directly. */
    if (!manager->inject_thread && !MOUSEFIX_TESTING)
        return;

    /* Write the whole batch or none of it. A partial batch (an up without
       its down, say) would leave the target in a state MouseFix cannot see;
       dropping and counting is the honest failure. */
    bool queued = false;
    EnterCriticalSection(&manager->inject_cs);
    if (manager->inject_count + count <= DEBOUNCE_INJECT_QUEUE_CAP)
    {
        for (int i = 0; i < count; i++)
        {
            manager->inject_queue[manager->inject_count].input = inputs[i];
            manager->inject_queue[manager->inject_count].button = buttons ? buttons[i] : MOUSE_BUTTON_UNKNOWN;
            manager->inject_queue[manager->inject_count].completes_replay = false;
            manager->inject_count++;
        }
        queued = true;
    }
    else
    {
        manager->droppedBatches++;
    }
    LeaveCriticalSection(&manager->inject_cs);

    if (queued && manager->inject_event)
        SetEvent(manager->inject_event);
}

/* Queue a replay up+down atomically: both entries or neither. A half-written
   batch (an up without its down, or the reverse) would leave the target with
   a button it believes is stuck. */
static bool debounce_enqueue_replay(DebounceManager *manager, MouseButton button, const INPUT inputs[2])
{
    bool queued = false;
    EnterCriticalSection(&manager->inject_cs);
    if (manager->inject_count + 2 <= DEBOUNCE_INJECT_QUEUE_CAP)
    {
        int base = manager->inject_count;
        manager->inject_queue[base].input = inputs[0];
        manager->inject_queue[base].button = button;
        manager->inject_queue[base].completes_replay = false;
        manager->inject_queue[base + 1].input = inputs[1];
        manager->inject_queue[base + 1].button = button;
        manager->inject_queue[base + 1].completes_replay = true;
        manager->inject_count += 2;
        queued = true;
    }
    else
    {
        manager->droppedBatches++;
    }
    LeaveCriticalSection(&manager->inject_cs);
    if (queued && manager->inject_event)
        SetEvent(manager->inject_event);
    return queued;
}

bool debounce_init(DebounceManager *manager)
{
    if (!manager)
        return false;

    memset(manager, 0, sizeof(DebounceManager));
    manager->send_input = SendInput;

    /* Fresh-install default state: every button monitored, default thresholds,
       and drag protection on for the left button only. */
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        manager->buttons[i].thresholdMs = default_thresholds[i];
        manager->buttons[i].isMonitored = true;
        manager->buttons[i].smartDragEnabled = (i == MOUSE_BUTTON_LEFT);
    }

    LARGE_INTEGER freq;
    manager->qpc_available = QueryPerformanceFrequency(&freq) != 0;
    manager->qpc_frequency = manager->qpc_available ? freq.QuadPart : 0;

    InitializeCriticalSection(&manager->cs);
    manager->cs_ready = true;

    /* The queue lock is initialized in both builds: the unit tests push to the
       queue without running the worker thread. */
    InitializeCriticalSection(&manager->inject_cs);
    manager->inject_cs_ready = true;

    if (!MOUSEFIX_TESTING)
    {
        manager->inject_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!manager->inject_event)
        {
            debounce_cleanup(manager);
            return false;
        }

        manager->inject_thread = CreateThread(NULL, 0, debounce_injection_thread, manager, 0, NULL);
        if (!manager->inject_thread)
        {
            debounce_cleanup(manager);
            return false;
        }
    }

    return true;
}

/* Stop the injection worker without touching the locks: the shutdown path
   sends the final ups after this returns and needs the manager usable. */
bool debounce_stop(DebounceManager *manager)
{
    if (!manager || !manager->inject_thread)
        return true;

    InterlockedExchange(&manager->inject_stop, 1);
    if (manager->inject_event)
        SetEvent(manager->inject_event);

    DWORD wait = WaitForSingleObject(manager->inject_thread, 2000);
    CloseHandle(manager->inject_thread);
    manager->inject_thread = NULL;
    return wait == WAIT_OBJECT_0;
}

/* Release every mouse button once. An extra up for a button that is already
   up produces no window message, so this is safe unconditionally, and it
   guarantees no target is left thinking a button is held. */
void debounce_flush_all_ups(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return;

    INPUT inputs[MOUSE_BUTTON_COUNT];
    MouseButton buttons[MOUSE_BUTTON_COUNT];
    int count = 0;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        DWORD flags, mouse_data;
        if (get_button_up((MouseButton)i, &flags, &mouse_data))
        {
            fill_mouse_input(&inputs[count], flags, mouse_data);
            buttons[count] = (MouseButton)i;
            count++;
        }
    }
    debounce_inject_events(manager, inputs, buttons, count);
}

void debounce_cleanup(DebounceManager *manager)
{
    if (!manager)
        return;

    bool thread_stopped = debounce_stop(manager);
    if (manager->inject_event)
    {
        CloseHandle(manager->inject_event);
        manager->inject_event = NULL;
    }

    /* If the worker did not stop in time it may still be inside SendInput and
       will touch these sections when it returns. Deleting them under it is a
       use-after-free; leaving them in place (the process is exiting) is safe. */
    if (thread_stopped)
    {
        if (manager->inject_cs_ready)
        {
            DeleteCriticalSection(&manager->inject_cs);
            manager->inject_cs_ready = false;
        }
        if (manager->cs_ready)
        {
            DeleteCriticalSection(&manager->cs);
            manager->cs_ready = false;
        }
    }
}

bool debounce_process_event(DebounceManager *manager, const MouseEvent *event)
{
    if (!manager || !event || event->button < 0 || event->button >= MOUSE_BUTTON_COUNT)
        return false;

    EnterCriticalSection(&manager->cs);

    ButtonDebounceData *data = &manager->buttons[event->button];

    if (event->is_injected)
    {
        LeaveCriticalSection(&manager->cs);
        return false;
    }

    if (!data->isMonitored)
    {
        LeaveCriticalSection(&manager->cs);
        return false;
    }

    bool should_block = false;
    bool replay_press = false;

    /* Wheel handling */
    if (event->button == MOUSE_BUTTON_WHEEL)
    {
        int32_t wheel_delta = event->data;
        int32_t direction_sign = (wheel_delta > 0) ? 1 : (wheel_delta < 0) ? -1 : 0;

        if (direction_sign == 0)
        {
            LeaveCriticalSection(&manager->cs);
            return false;
        }

        if (data->wheelDirection != 0 && data->wheelDirection != direction_sign)
        {
            uint64_t elapsed_time = event->timestamp - data->previousTime;
            if (timestamp_to_ms(elapsed_time) <= data->thresholdMs)
            {
                data->blocks++;
                should_block = true;
            }
        }

        data->wheelDirection = direction_sign;
        data->previousTime = event->timestamp;
    }
    /* Button handling - state machine */
    else
    {
        uint64_t now = event->timestamp;
        uint64_t elapsed = now - data->previousTime;

        if (event->is_down)
        {
            switch (data->state)
            {
            case BTN_STATE_IDLE:
                if (timestamp_to_ms(elapsed) <= data->thresholdMs)
                {
                    data->state = BTN_STATE_BLOCKED;
                    data->blocks++;
                    should_block = true;
                }
                else
                {
                    data->state = BTN_STATE_PRESSED;
                    data->downTime = now;
                    data->downPoint.x = event->x;
                    data->downPoint.y = event->y;
                }
                break;

            case BTN_STATE_PRESSED:
                /* A second down without an up in between is the same
                   physical press reported twice. Swallow the duplicate but
                   keep PRESSED so the real up still reaches the app. */
                data->blocks++;
                should_block = true;
                break;

            case BTN_STATE_CONFIRMING:
                if (data->releaseWasDrag)
                {
                    /* A bounce press during a real drag: swallow this whole
                       press and stay in the drag. Keep the original press
                       point and time so the drag is not broken, and replay
                       nothing. */
                    data->state = BTN_STATE_PRESSED;
                    should_block = true;
                }
                else
                {
                    /* A new press arrived while the previous (slow-click) drag
                       release is still held. Swallow this physical press and
                       replay it as release + press, so the target sees a
                       complete click and the drag ends in the same instant. */
                    data->state = BTN_STATE_PRESSED;
                    data->replayInflight = true;
                    data->downTime = now;
                    data->downPoint.x = event->x;
                    data->downPoint.y = event->y;
                    should_block = true;
                    replay_press = true;
                }
                break;

            case BTN_STATE_BLOCKED:
                /* Another report of the press whose up has not arrived yet.
                   The pair was already counted when it entered BLOCKED, so
                   swallow this one without counting it a second time. */
                should_block = true;
                break;
            }
        }
        else
        {
            switch (data->state)
            {
            case BTN_STATE_IDLE:
                break;

            case BTN_STATE_BLOCKED:
                /* The matching press was already counted; blocking the
                   release keeps the pair consistent without counting twice. */
                data->state = BTN_STATE_IDLE;
                should_block = true;
                break;

            case BTN_STATE_PRESSED:
                /* The replayed up+down is still on its way. A physical up
                   that arrives first would reach the target before the replay
                   and leave it with the button held; hold it back until the
                   worker confirms the replay is sent. */
                if (data->replayInflight || data->upGated)
                {
                    if (!data->upGated)
                    {
                        data->upGated = true;
                        data->gatedUpTime = now;
                    }
                    should_block = true;
                    break;
                }
                if (data->smartDragEnabled)
                {
                    uint64_t holdTime = now - data->downTime;
                    int64_t dx = (int64_t)event->x - data->downPoint.x;
                    int64_t dy = (int64_t)event->y - data->downPoint.y;
                    int64_t distSq = dx * dx + dy * dy;

                    bool movedPastThreshold = distSq > SMART_DRAG_DIST_THRESHOLD_SQ;
                    if (timestamp_to_ms(holdTime) > SMART_DRAG_HOLD_THRESHOLD_MS || movedPastThreshold)
                    {
                        data->state = BTN_STATE_CONFIRMING;
                        data->confirmStartTime = now;
                        data->releaseWasDrag = movedPastThreshold;
                        should_block = true;
                    }
                    else
                    {
                        data->state = BTN_STATE_IDLE;
                        data->releaseWasDrag = false;
                    }
                }
                else
                {
                    data->state = BTN_STATE_IDLE;
                    data->releaseWasDrag = false;
                }
                break;

            case BTN_STATE_CONFIRMING:
                /* Held for the confirm window and replayed, not dropped. */
                should_block = true;
                break;
            }
        }

        data->previousTime = now;
    }

    LeaveCriticalSection(&manager->cs);

    /* Queue the held-back release followed by the replayed press. The two go
       in one SendInput batch so their order is guaranteed. */
    if (replay_press)
    {
        DWORD up_flags, up_data, down_flags, down_data;
        if (get_button_up(event->button, &up_flags, &up_data) &&
            get_button_down(event->button, &down_flags, &down_data))
        {
            INPUT inputs[2];
            fill_mouse_input(&inputs[0], up_flags, up_data);
            fill_mouse_input(&inputs[1], down_flags, down_data);
            if (!debounce_enqueue_replay(manager, event->button, inputs))
            {
                EnterCriticalSection(&manager->cs);
                manager->buttons[event->button].state = BTN_STATE_IDLE;
                manager->buttons[event->button].releaseWasDrag = false;
                manager->buttons[event->button].replayInflight = false;
                LeaveCriticalSection(&manager->cs);
            }
        }
    }

    return should_block;
}

void debounce_check_deferred_releases(DebounceManager *manager)
{
    if (!manager)
        return;

    INPUT inputs[MOUSE_BUTTON_COUNT] = {0};
    MouseButton buttons[MOUSE_BUTTON_COUNT];
    int count = 0;

    EnterCriticalSection(&manager->cs);
    uint64_t now = debounce_get_timestamp(manager);

    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        ButtonDebounceData *data = &manager->buttons[i];
        if (data->state == BTN_STATE_CONFIRMING)
        {
            uint64_t elapsed_ms = timestamp_to_ms(now - data->confirmStartTime);
            if (elapsed_ms >= SMART_DRAG_CONFIRM_TIMEOUT_MS)
            {
                DWORD flags, mouse_data;
                data->state = BTN_STATE_IDLE;
                data->releaseWasDrag = false;
                if (get_button_up((MouseButton)i, &flags, &mouse_data))
                {
                    fill_mouse_input(&inputs[count], flags, mouse_data);
                    buttons[count] = (MouseButton)i;
                    count++;
                }
            }
        }
        else if (data->upGated &&
                 (!data->replayInflight ||
                  timestamp_to_ms(now - data->gatedUpTime) >= 1000))
        {
            /* A physical release was held behind the replay. Send it once the
               replay is on the wire; if the worker never confirms (it hung),
               the timeout keeps the button from staying stuck forever. */
            DWORD flags, mouse_data;
            data->upGated = false;
            data->replayInflight = false;
            data->state = BTN_STATE_IDLE;
            data->releaseWasDrag = false;
            if (get_button_up((MouseButton)i, &flags, &mouse_data))
            {
                fill_mouse_input(&inputs[count], flags, mouse_data);
                buttons[count] = (MouseButton)i;
                count++;
            }
        }
    }
    LeaveCriticalSection(&manager->cs);

    debounce_enqueue_inputs(manager, inputs, buttons, count);
}

void debounce_set_threshold(DebounceManager *manager, MouseButton button, uint32_t threshold_ms, uint32_t min_threshold_ms, uint32_t max_threshold_ms)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT)
        return;
    if (threshold_ms < min_threshold_ms || threshold_ms > max_threshold_ms)
        return;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].thresholdMs = threshold_ms;
    LeaveCriticalSection(&manager->cs);
}

void debounce_apply_preset(DebounceManager *manager, const DebouncePreset *preset)
{
    if (!manager || !preset)
        return;

    EnterCriticalSection(&manager->cs);
    manager->buttons[MOUSE_BUTTON_LEFT].thresholdMs = preset->left;
    manager->buttons[MOUSE_BUTTON_RIGHT].thresholdMs = preset->right;
    manager->buttons[MOUSE_BUTTON_MIDDLE].thresholdMs = preset->middle;
    manager->buttons[MOUSE_BUTTON_X1].thresholdMs = preset->x1;
    manager->buttons[MOUSE_BUTTON_X2].thresholdMs = preset->x2;
    manager->buttons[MOUSE_BUTTON_WHEEL].thresholdMs = preset->wheel;
    LeaveCriticalSection(&manager->cs);
}

bool debounce_matches_preset(DebounceManager *manager, const DebouncePreset *preset)
{
    if (!manager || !preset)
        return false;

    EnterCriticalSection(&manager->cs);
    bool match = manager->buttons[MOUSE_BUTTON_LEFT].thresholdMs == preset->left &&
                 manager->buttons[MOUSE_BUTTON_RIGHT].thresholdMs == preset->right &&
                 manager->buttons[MOUSE_BUTTON_MIDDLE].thresholdMs == preset->middle &&
                 manager->buttons[MOUSE_BUTTON_X1].thresholdMs == preset->x1 &&
                 manager->buttons[MOUSE_BUTTON_X2].thresholdMs == preset->x2 &&
                 manager->buttons[MOUSE_BUTTON_WHEEL].thresholdMs == preset->wheel;
    LeaveCriticalSection(&manager->cs);
    return match;
}

void debounce_set_smart_drag(DebounceManager *manager, MouseButton button, bool enabled)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT)
        return;

    INPUT release = {0};
    bool have_release = false;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].smartDragEnabled = enabled;

    /* Turning Smart Drag off must not strand a release that was already held
       back: the physical up was swallowed, so send it or the OS keeps seeing
       the button as pressed. */
    if (!enabled)
    {
        have_release = take_pending_release_locked(manager, button, &release);
        if (!have_release)
            have_release = take_gated_release_locked(manager, button, &release);
    }
    LeaveCriticalSection(&manager->cs);

    if (have_release)
        debounce_enqueue_inputs(manager, &release, &button, 1);
}

DebounceButtonConfig debounce_get_button_config(DebounceManager *manager, MouseButton button)
{
    DebounceButtonConfig config = {0};
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT)
        return config;

    EnterCriticalSection(&manager->cs);
    config.threshold_ms = manager->buttons[button].thresholdMs;
    config.monitored = manager->buttons[button].isMonitored;
    config.smart_drag_enabled = manager->buttons[button].smartDragEnabled;
    LeaveCriticalSection(&manager->cs);
    return config;
}

void debounce_set_monitored(DebounceManager *manager, MouseButton button, bool monitored)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT)
        return;

    INPUT release = {0};
    bool have_release = false;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].isMonitored = monitored;
    if (!monitored)
    {
        /* Turning a button off must not strand a held-back release: the
           physical up was swallowed, so send it before dropping the state or
           the OS keeps seeing the button as pressed. */
        have_release = take_pending_release_locked(manager, button, &release);
        if (!have_release)
            have_release = take_gated_release_locked(manager, button, &release);
        manager->buttons[button].state = BTN_STATE_IDLE;
        manager->buttons[button].releaseWasDrag = false;
        manager->buttons[button].wheelDirection = 0;
        manager->buttons[button].replayInflight = false;
        manager->buttons[button].upGated = false;
    }
    LeaveCriticalSection(&manager->cs);

    if (have_release)
        debounce_enqueue_inputs(manager, &release, &button, 1);
}


bool debounce_has_pending_releases(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return false;

    EnterCriticalSection(&manager->cs);
    bool pending = false;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (manager->buttons[i].state == BTN_STATE_CONFIRMING ||
            manager->buttons[i].upGated)
        {
            pending = true;
            break;
        }
    }
    LeaveCriticalSection(&manager->cs);
    return pending;
}

/* Flush every held-back release synchronously. Called at shutdown, after the
   hook is uninstalled, so calling SendInput here is safe (we are not in the
   hook callback). */
void debounce_flush_pending_releases(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return;

    INPUT inputs[MOUSE_BUTTON_COUNT] = {0};
    MouseButton buttons[MOUSE_BUTTON_COUNT];
    int count = 0;

    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (take_pending_release_locked(manager, (MouseButton)i, &inputs[count]))
        {
            buttons[count] = (MouseButton)i;
            count++;
        }
    }
    LeaveCriticalSection(&manager->cs);

    debounce_inject_events(manager, inputs, buttons, count);
}

uint32_t debounce_get_total_blocks(DebounceManager *manager)
{
    if (!manager)
        return 0;

    EnterCriticalSection(&manager->cs);
    uint32_t total = 0;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
        total += manager->buttons[i].blocks;
    LeaveCriticalSection(&manager->cs);
    return total;
}

uint32_t debounce_get_button_blocks(DebounceManager *manager, MouseButton button)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT)
        return 0;

    EnterCriticalSection(&manager->cs);
    uint32_t blocks = manager->buttons[button].blocks;
    LeaveCriticalSection(&manager->cs);
    return blocks;
}

const char *debounce_get_button_name(MouseButton button)
{
    switch (button)
    {
    case MOUSE_BUTTON_LEFT:   return "Left";
    case MOUSE_BUTTON_RIGHT:  return "Right";
    case MOUSE_BUTTON_MIDDLE: return "Middle";
    case MOUSE_BUTTON_X1:     return "4th";
    case MOUSE_BUTTON_X2:     return "5th";
    case MOUSE_BUTTON_WHEEL:  return "Wheel";
    default:                  return "Unknown";
    }
}

bool debounce_is_any_monitored(DebounceManager *manager)
{
    if (!manager)
        return false;

    EnterCriticalSection(&manager->cs);
    bool any = false;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (manager->buttons[i].isMonitored)
        {
            any = true;
            break;
        }
    }
    LeaveCriticalSection(&manager->cs);
    return any;
}

void debounce_reset_statistics(DebounceManager *manager)
{
    if (!manager)
        return;

    /* A button in the confirm window has a held-back release. Dropping the
       state without sending it leaves the OS thinking the button is down. */
    INPUT releases[MOUSE_BUTTON_COUNT] = {0};
    MouseButton release_buttons[MOUSE_BUTTON_COUNT];
    int release_count = 0;

    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (take_pending_release_locked(manager, (MouseButton)i, &releases[release_count]))
        {
            release_buttons[release_count] = (MouseButton)i;
            release_count++;
        }
        else if (take_gated_release_locked(manager, (MouseButton)i, &releases[release_count]))
        {
            release_buttons[release_count] = (MouseButton)i;
            release_count++;
        }

        manager->buttons[i].blocks = 0;
        /* A press already blocked as bounce has not seen its up yet. Clearing
           BLOCKED here would let that up through as a release the target never
           saw a press for, so keep BLOCKED and let it swallow the up. */
        if (manager->buttons[i].state != BTN_STATE_BLOCKED)
            manager->buttons[i].state = BTN_STATE_IDLE;
        manager->buttons[i].releaseWasDrag = false;
        manager->buttons[i].wheelDirection = 0;
        manager->buttons[i].replayInflight = false;
        manager->buttons[i].upGated = false;
    }
    LeaveCriticalSection(&manager->cs);

    debounce_enqueue_inputs(manager, releases, release_buttons, release_count);
}
