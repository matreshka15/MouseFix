#include "debouncer.h"
#include "time_manager.h"
#include <string.h>

/*
 * Per-button state machine: bounce filtering plus Smart Drag.
 *
 *   IDLE --down--> PRESSED --up (short, no move)--> IDLE
 *     |               |
 *     |               | up after >200 ms hold or >5 px move, Smart Drag on
 *     |               v
 *     |          CONFIRMING --150 ms--> release queued --worker confirms--> IDLE
 *     |
 *     | down within threshold after an up
 *     v
 *   BLOCKED --up--> IDLE
 *
 * A down that arrives while PRESSED is the same physical press reported
 * again. Precision touchpads do this; it is swallowed, but the state stays
 * PRESSED so the real up still reaches the application.
 *
 * The confirm window's release is queued for the injector worker instead of
 * being sent inline. The button stays CONFIRMING (with releaseQueued) until
 * the worker confirms the up is on the wire, so a press that arrives in that
 * window is replayed *after* the release instead of overtaking it.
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

uint64_t debounce_get_timestamp(DebounceManager *manager)
{
    if (manager && manager->use_test_time)
        return manager->test_time_us;
    if (manager && manager->time_source)
        return time_manager_get_current_time(manager->time_source);
    return GetTickCount64() * 1000;
}

void debounce_set_time_source(DebounceManager *manager, const TimeManager *time_source)
{
    if (manager)
        manager->time_source = time_source;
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

/* Build a held-back release without changing state. Called with manager->cs
   held; the caller commits only after the event is queued. */
static bool build_pending_release_locked(DebounceManager *manager, MouseButton button, INPUT *input)
{
    ButtonDebounceData *data = &manager->buttons[button];
    if (data->state != BTN_STATE_CONFIRMING)
        return false;

    DWORD flags, mouse_data;
    if (!get_button_up(button, &flags, &mouse_data))
        return false;

    fill_mouse_input(input, flags, mouse_data);
    return true;
}

/* Build a gated physical release without changing state. */
static bool build_gated_release_locked(DebounceManager *manager, MouseButton button, INPUT *input)
{
    ButtonDebounceData *data = &manager->buttons[button];
    if (!data->upGated)
        return false;

    DWORD flags, mouse_data;
    if (!get_button_up(button, &flags, &mouse_data))
        return false;

    fill_mouse_input(input, flags, mouse_data);
    return true;
}

static void complete_pending_release_locked(DebounceManager *manager, MouseButton button)
{
    ButtonDebounceData *data = &manager->buttons[button];
    data->state = BTN_STATE_IDLE;
    data->releaseWasDrag = false;
}

static void complete_gated_release_locked(DebounceManager *manager, MouseButton button)
{
    ButtonDebounceData *data = &manager->buttons[button];
    data->upGated = false;
    data->replayInflight = false;
    data->state = BTN_STATE_IDLE;
    data->releaseWasDrag = false;
    if (data->releaseQueued)
    {
        /* The gated up already releases the button, so this gate is spent:
           cancel it and invalidate any in-flight confirmation for it. */
        data->releaseQueued = false;
        data->releaseSerial++;
    }
}

/* Queue the one compensating UP for a button whose injected batch failed.
   Called with manager->cs held; this only takes inject_cs, the same nesting
   as every other enqueue. The entry is tagged so a failed compensation is not
   compensated again: SendInput keeps being refused while an elevated window
   is foreground, so retrying would feed itself forever. If the queue refuses
   the entry the button stays reset and the UP is dropped, not retried. */
static void queue_compensation_locked(DebounceManager *manager, MouseButton button)
{
    DWORD flags, mouse_data;
    if (!get_button_up(button, &flags, &mouse_data))
        return;

    /* The unit tests have no worker thread; they read the queue directly. */
    if (!manager->inject_thread && !MOUSEFIX_TESTING)
    {
        manager->droppedBatches++;
        return;
    }

    EnterCriticalSection(&manager->inject_cs);
    if (manager->inject_count < DEBOUNCE_INJECT_QUEUE_CAP)
    {
        DebounceInjectEntry *entry = &manager->inject_queue[manager->inject_count];
        fill_mouse_input(&entry->input, flags, mouse_data);
        entry->button = button;
        entry->kind = DEBOUNCE_INJECT_NORMAL;
        entry->release_serial = 0;
        entry->compensation = true;
        manager->inject_count++;

        if (manager->inject_event && !SetEvent(manager->inject_event))
        {
            manager->inject_count--;
            manager->droppedBatches++;
        }
    }
    else
    {
        manager->droppedBatches++;
    }
    LeaveCriticalSection(&manager->inject_cs);
}

/* The OS never saw the failed batch: reset the button and queue exactly one
   compensating UP. Called with manager->cs held. */
static void compensate_button_locked(DebounceManager *manager, MouseButton button)
{
    ButtonDebounceData *data = &manager->buttons[button];
    data->state = BTN_STATE_IDLE;
    data->releaseWasDrag = false;
    data->replayInflight = false;
    data->upGated = false;
    if (data->releaseQueued)
    {
        /* The failed release is spent and this reset ends its window; bump the
           generation so a late confirmation for it cannot clear a newer one. */
        data->releaseQueued = false;
        data->releaseSerial++;
    }
    queue_compensation_locked(manager, button);
}

/* Apply a failed batch. Every button the batch touched is reset and gets one
   compensating UP, except:
   - a PENDING_RELEASE entry whose generation is not the current gate, or a
     REPLAY_END entry whose replay already ended, was superseded by a forced
     reset or a newer gesture, so touching it would stomp the newer window;
   - an entry tagged `compensation` already is the UP for its button; a failed
     compensation must not compensate itself.
   Called with manager->cs held. */
static void compensate_failed_batch_locked(DebounceManager *manager, const DebounceInjectEntry *batch, int count)
{
    bool compensated[MOUSE_BUTTON_COUNT] = {false};

    for (int i = 0; i < count; i++)
    {
        MouseButton button = batch[i].button;
        if (button < 0 || button >= MOUSE_BUTTON_COUNT)
            continue;
        if (batch[i].compensation || compensated[button])
            continue;

        ButtonDebounceData *data = &manager->buttons[button];
        if (batch[i].kind == DEBOUNCE_INJECT_PENDING_RELEASE &&
            (!data->releaseQueued || batch[i].release_serial != data->releaseSerial))
            continue;
        if (batch[i].kind == DEBOUNCE_INJECT_REPLAY_END && !data->replayInflight)
            continue;

        compensated[button] = true;
        compensate_button_locked(manager, button);
    }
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
            bool ok = debounce_inject_events(manager, batch, count);

            /* The replay is on the wire now, so a physical up that was held
               back may finally go out. A failed send means the target never
               saw the replayed press, so a later up would be an orphan and
               the field is cleared instead. */
            debounce_complete_injection(manager, batch, count, ok);
        }
    }

    return 0;
}

/* Send one batch and, if the injection is refused (UIPI blocks a foreground
   elevated window, or SendInput simply fails), reset the affected buttons and
   queue one compensating UP each: the OS never saw the events, so leaving a
   stale PRESSED or CONFIRMING state behind would make the software disagree
   with reality and the target could keep a button held. A stale entry (see
   compensate_failed_batch_locked) is a no-op. */
bool debounce_inject_events(DebounceManager *manager, const DebounceInjectEntry *batch, int count)
{
    if (!manager || !batch || count <= 0 || count > DEBOUNCE_INJECT_QUEUE_CAP ||
        !manager->cs_ready)
        return false;

    INPUT inputs[DEBOUNCE_INJECT_QUEUE_CAP];
    for (int i = 0; i < count; i++)
        inputs[i] = batch[i].input;

    UINT sent = manager->send_input
        ? manager->send_input((UINT)count, inputs, sizeof(INPUT))
        : SendInput((UINT)count, inputs, sizeof(INPUT));

    if (sent == (UINT)count)
        return true;

    EnterCriticalSection(&manager->cs);
    compensate_failed_batch_locked(manager, batch, count);
    LeaveCriticalSection(&manager->cs);
    return false;
}

/* Apply the worker's outcome for one injected batch. Ending a replay clears
   the in-flight flag, which lets a held-back physical up go out. A confirmed
   held-back release clears the gate: the button returns to IDLE only if it
   still holds its confirm window. A press that arrived meanwhile has already
   moved the state to PRESSED and the replay gate owns it now, so resetting on
   success would make the software disagree with the target.
   A failed batch never reached the target: the affected buttons are reset and
   get the same exactly-one compensating UP as the send path, and a stale
   entry is a no-op so it cannot stomp a newer window.
   The unit tests call this directly to exercise the completion path without
   a worker thread. */
void debounce_complete_injection(DebounceManager *manager, const DebounceInjectEntry *batch, int count, bool ok)
{
    if (!manager || !batch || count <= 0 || !manager->cs_ready)
        return;

    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < count; i++)
    {
        if (batch[i].button < 0 || batch[i].button >= MOUSE_BUTTON_COUNT)
            continue;

        ButtonDebounceData *button = &manager->buttons[batch[i].button];

        if (batch[i].kind == DEBOUNCE_INJECT_PENDING_RELEASE)
        {
            /* A forced reset (recovery, config change, watchdog) bumps the
               generation, so a completion for an aborted gate must be a
               no-op: it neither clears the newer gate nor resets the state
               the newer confirm window owns. */
            if (!button->releaseQueued ||
                batch[i].release_serial != button->releaseSerial)
                continue;

            if (!ok)
            {
                /* The release never reached the target: reset the button and
                   queue its one compensating UP. */
                compensate_button_locked(manager, batch[i].button);
                continue;
            }

            /* The queued release is on the wire. The gate is spent, but only
               a button still holding its confirm window returns to IDLE: a
               press that arrived meanwhile has already moved the state to
               PRESSED and the replay gate owns it now. */
            button->releaseQueued = false;
            if (button->state == BTN_STATE_CONFIRMING)
            {
                button->state = BTN_STATE_IDLE;
                button->releaseWasDrag = false;
            }
            continue;
        }

        if (batch[i].kind != DEBOUNCE_INJECT_REPLAY_END)
            continue;

        /* A replay that already ended was superseded (a forced reset or a
           newer replay); completing it must not reset the current gesture. */
        bool was_inflight = button->replayInflight;
        button->replayInflight = false;
        if (!ok && was_inflight)
            compensate_button_locked(manager, batch[i].button);
    }
    LeaveCriticalSection(&manager->cs);
}

/* Queue injected events; one SendInput call per batch keeps their order.
   `kinds` (may be NULL for all NORMAL) labels each entry so the worker's
   completion knows which entries end a replay or confirm a held release;
   `serials` (may be NULL for all 0) stamps the release generation on
   PENDING_RELEASE entries.
   Callers hold manager->cs; this only takes inject_cs. */
static bool debounce_enqueue_inputs(DebounceManager *manager, const INPUT *inputs, const MouseButton *buttons,
                                    int count, const DebounceInjectKind *kinds, const uint32_t *serials)
{
    if (!manager || !inputs || count < 0)
        return false;
    if (count == 0)
        return true;

    /* The unit tests have no worker thread; they read the queue directly. */
    if (!manager->inject_thread && !MOUSEFIX_TESTING)
        return false;

    /* Write the whole batch or none of it. A partial batch (an up without
       its down, say) would leave the target in a state MouseFix cannot see;
       dropping and counting is the honest failure. */
    bool queued = false;
    EnterCriticalSection(&manager->inject_cs);
    if (manager->inject_count + count <= DEBOUNCE_INJECT_QUEUE_CAP)
    {
        int start = manager->inject_count;
        for (int i = 0; i < count; i++)
        {
            manager->inject_queue[start + i].input = inputs[i];
            manager->inject_queue[start + i].button = buttons ? buttons[i] : MOUSE_BUTTON_UNKNOWN;
            manager->inject_queue[start + i].kind =
                kinds ? kinds[i] : DEBOUNCE_INJECT_NORMAL;
            manager->inject_queue[start + i].release_serial =
                serials ? serials[i] : 0;
            manager->inject_queue[start + i].compensation = false;
        }
        manager->inject_count = start + count;

        if (!manager->inject_event || SetEvent(manager->inject_event))
        {
            queued = true;
        }
        else
        {
            manager->inject_count = start;
            manager->droppedBatches++;
        }
    }
    else
    {
        manager->droppedBatches++;
    }
    LeaveCriticalSection(&manager->inject_cs);
    return queued;
}

/* Queue a replay up+down atomically: both entries or neither. A half-written
   batch (an up without its down, or the reverse) would leave the target with
   a button it believes is stuck. Callers hold manager->cs. */
static bool debounce_enqueue_replay(DebounceManager *manager, MouseButton button, const INPUT inputs[2])
{
    bool queued = false;
    EnterCriticalSection(&manager->inject_cs);
    if (manager->inject_count + 2 <= DEBOUNCE_INJECT_QUEUE_CAP)
    {
        int base = manager->inject_count;
        manager->inject_queue[base].input = inputs[0];
        manager->inject_queue[base].button = button;
        manager->inject_queue[base].kind = DEBOUNCE_INJECT_NORMAL;
        manager->inject_queue[base].release_serial = 0;
        manager->inject_queue[base].compensation = false;
        manager->inject_queue[base + 1].input = inputs[1];
        manager->inject_queue[base + 1].button = button;
        manager->inject_queue[base + 1].kind = DEBOUNCE_INJECT_REPLAY_END;
        manager->inject_queue[base + 1].release_serial = 0;
        manager->inject_queue[base + 1].compensation = false;
        manager->inject_count = base + 2;

        if (!manager->inject_event || SetEvent(manager->inject_event))
        {
            queued = true;
        }
        else
        {
            manager->inject_count = base;
            manager->droppedBatches++;
        }
    }
    else
    {
        manager->droppedBatches++;
    }
    LeaveCriticalSection(&manager->inject_cs);
    return queued;
}

bool debounce_init(DebounceManager *manager)
{
    if (!manager)
        return false;

    memset(manager, 0, sizeof(DebounceManager));
    manager->send_input = SendInput;
    manager->can_inject_to_target = input_target_allows_injection;
    manager->use_test_time = false;

    /* Fresh-install default state: every button monitored, default thresholds,
       and drag protection on for the left button only. */
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        manager->buttons[i].thresholdMs = default_thresholds[i];
        manager->buttons[i].isMonitored = true;
        manager->buttons[i].smartDragEnabled = (i == MOUSE_BUTTON_LEFT);
    }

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
bool debounce_stop(DebounceManager *manager, DWORD timeout_ms)
{
    if (!manager || !manager->inject_thread)
        return true;

    InterlockedExchange(&manager->inject_stop, 1);
    if (manager->inject_event)
        SetEvent(manager->inject_event);

    DWORD wait = WaitForSingleObject(manager->inject_thread, timeout_ms);
    if (wait != WAIT_OBJECT_0)
        return false;

    CloseHandle(manager->inject_thread);
    manager->inject_thread = NULL;
    return true;
}

/* Release every mouse button once. An extra up for a button that is already
   up produces no window message, so this is safe unconditionally, and it
   guarantees no target is left thinking a button is held. */
void debounce_flush_all_ups(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return;

    DebounceInjectEntry batch[MOUSE_BUTTON_COUNT];
    memset(batch, 0, sizeof(batch));
    int count = 0;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        DWORD flags, mouse_data;
        if (get_button_up((MouseButton)i, &flags, &mouse_data))
        {
            fill_mouse_input(&batch[count].input, flags, mouse_data);
            batch[count].button = (MouseButton)i;
            batch[count].kind = DEBOUNCE_INJECT_NORMAL;
            count++;
        }
    }
    debounce_inject_events(manager, batch, count);

    /* The flush just released every button directly, so no queued release is
       owed to the target any more. Cancel every gate and invalidate the
       in-flight confirmations so a late completion cannot touch a newer
       one. */
    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        if (manager->buttons[i].releaseQueued)
        {
            manager->buttons[i].releaseQueued = false;
            manager->buttons[i].releaseSerial++;
        }
    }
    LeaveCriticalSection(&manager->cs);
}

void debounce_cleanup(DebounceManager *manager)
{
    if (!manager)
        return;

    HANDLE thread = manager->inject_thread;
    bool thread_stopped = debounce_stop(manager, 0);

    /* If the worker did not stop, it may still be inside SendInput and will
       touch the event and both critical sections when it returns. Keep every
       resource alive; the process exit will reclaim them. */
    if (!thread_stopped)
        return;

    /* A worker that exited after main's stop timed out may still have had
       held buttons. The hook is already uninstalled whenever this path
       matters, so a direct flush is safe before the event and locks below
       are freed; the normal shutdown path already flushed, and its second
       stop returns before this branch because inject_thread is NULL. */
    if (thread)
        debounce_flush_all_ups(manager);

    /* Teardown: nothing runs the release timer any more, so a deferred
       recovery retry can never happen. */
    manager->recoveryPending = false;

    if (manager->inject_event)
    {
        CloseHandle(manager->inject_event);
        manager->inject_event = NULL;
    }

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

bool debounce_process_event(DebounceManager *manager, const MouseEvent *event)
{
    if (!manager || !event || event->button < 0 || event->button >= MOUSE_BUTTON_COUNT ||
        !manager->cs_ready)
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

        /* A reversal inside the threshold is blocked once. After that the
           latch is spent, so the next notch in the new direction, or a step
           back to the original one, reaches the target. */
        if (data->wheelDirection != 0 && data->wheelDirection != direction_sign)
        {
            uint64_t elapsed_time = event->timestamp - data->previousTime;
            if (timestamp_to_ms(elapsed_time) <= data->thresholdMs &&
                !data->wheelReversalLatched)
            {
                data->blocks++;
                manager->type_blocks[DEBOUNCE_BLOCK_WHEEL]++;
                data->wheelReversalLatched = true;
                should_block = true;
            }
            else
            {
                data->wheelReversalLatched = false;
            }
        }
        else
        {
            data->wheelReversalLatched = false;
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
                    manager->type_blocks[DEBOUNCE_BLOCK_BOUNCE]++;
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
                manager->type_blocks[DEBOUNCE_BLOCK_BOUNCE]++;
                should_block = true;
                break;

            case BTN_STATE_CONFIRMING:
                if (data->releaseWasDrag && !data->releaseQueued)
                {
                    /* Bounce press during a real drag: swallow the whole
                       press, keep the drag. Keep the original press point
                       and time so the drag is not broken, and replay
                       nothing. Once the held-back release is queued the drag
                       is ending, so a press must be replayed after it. */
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
                    bool drag_or_hold =
                        timestamp_to_ms(holdTime) > SMART_DRAG_HOLD_THRESHOLD_MS || movedPastThreshold;
                    bool can_hold_release =
                        drag_or_hold &&
                        manager->can_inject_to_target &&
                        manager->can_inject_to_target(event->x, event->y);
                    if (can_hold_release)
                    {
                        data->state = BTN_STATE_CONFIRMING;
                        data->confirmStartTime = now;
                        data->releaseWasDrag = movedPastThreshold;
                        /* Catching the release is a blocked event too: it is
                           withheld from the target until the confirm window
                           ends. Attribute it to DRAG once per held release. */
                        data->blocks++;
                        manager->type_blocks[DEBOUNCE_BLOCK_DRAG]++;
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

    /* Queue the held-back release followed by the replayed press while the
       button lock is still held. The batch is ordered, and a full queue leaves
       the original release pending instead of dropping both states. */
    if (replay_press)
    {
        /* Both helpers write their out params on success only; initialise so a
           short-circuited build cannot feed the inputs from stale stack. */
        DWORD up_flags = 0, up_data = 0, down_flags = 0, down_data = 0;
        bool built = get_button_up(event->button, &up_flags, &up_data) &&
                     get_button_down(event->button, &down_flags, &down_data);
        bool queued = false;
        if (built)
        {
            INPUT inputs[2];
            fill_mouse_input(&inputs[0], up_flags, up_data);
            fill_mouse_input(&inputs[1], down_flags, down_data);
            queued = debounce_enqueue_replay(manager, event->button, inputs);
        }

        if (!queued)
        {
            ButtonDebounceData *button_data = &manager->buttons[event->button];
            button_data->state = BTN_STATE_CONFIRMING;
            button_data->releaseWasDrag = false;
            button_data->replayInflight = false;
        }
    }

    LeaveCriticalSection(&manager->cs);
    return should_block;
}

/* What the timer must do for one queued timer entry once the batch is in the
   inject queue. */
enum
{
    DEFERRED_ACTION_NONE = 0,
    DEFERRED_ACTION_QUEUE_RELEASE,  /* held-back release awaiting confirmation */
    DEFERRED_ACTION_WATCHDOG,       /* queued release unconfirmed for too long */
    DEFERRED_ACTION_GATED           /* physical up that waited behind a replay */
};

void debounce_check_deferred_releases(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return;

    /* A recovery batch the inject queue refused earlier is retried here, on
       the timer tick, instead of at the moment the desktop came back. */
    if (manager->recoveryPending)
        (void)debounce_recover_from_lost_input(manager);

    INPUT inputs[MOUSE_BUTTON_COUNT] = {0};
    MouseButton buttons[MOUSE_BUTTON_COUNT];
    DebounceInjectKind kinds[MOUSE_BUTTON_COUNT];
    uint32_t serials[MOUSE_BUTTON_COUNT] = {0};
    uint8_t actions[MOUSE_BUTTON_COUNT] = {0};
    int count = 0;

    EnterCriticalSection(&manager->cs);
    uint64_t now = debounce_get_timestamp(manager);

    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        ButtonDebounceData *data = &manager->buttons[i];
        if (data->state == BTN_STATE_CONFIRMING)
        {
            if (data->releaseQueued)
            {
                /* The release is already on the wire. Wait for the injector
                   to confirm it; only a hung worker (the confirmation never
                   comes) trips the watchdog, which re-sends the up and ends
                   the gate so the OS cannot be left thinking the button is
                   held. */
                if (timestamp_to_ms(now - data->releaseQueuedTime) >=
                        DEBOUNCE_RELEASE_CONFIRM_TIMEOUT_MS &&
                    build_pending_release_locked(manager, (MouseButton)i, &inputs[count]))
                {
                    buttons[count] = (MouseButton)i;
                    kinds[count] = DEBOUNCE_INJECT_NORMAL;
                    actions[count] = DEFERRED_ACTION_WATCHDOG;
                    count++;
                }
                continue;
            }

            uint64_t elapsed_ms = timestamp_to_ms(now - data->confirmStartTime);
            if (elapsed_ms >= SMART_DRAG_CONFIRM_TIMEOUT_MS &&
                build_pending_release_locked(manager, (MouseButton)i, &inputs[count]))
            {
                /* Queue the held-back release but keep CONFIRMING: the button
                   must not look released until the worker confirms the up is
                   on the wire, or a new press replayed meanwhile could reach
                   the target ahead of the release. */
                buttons[count] = (MouseButton)i;
                kinds[count] = DEBOUNCE_INJECT_PENDING_RELEASE;
                serials[count] = data->releaseSerial + 1;
                actions[count] = DEFERRED_ACTION_QUEUE_RELEASE;
                count++;
            }
        }
        else if (data->upGated &&
                 (!data->replayInflight ||
                  timestamp_to_ms(now - data->gatedUpTime) >= 1000))
        {
            /* A physical release was held behind the replay. Send it once the
               replay is on the wire; if the worker never confirms (it hung),
               the timeout keeps the button from staying stuck forever. */
            if (build_gated_release_locked(manager, (MouseButton)i, &inputs[count]))
            {
                buttons[count] = (MouseButton)i;
                kinds[count] = DEBOUNCE_INJECT_NORMAL;
                actions[count] = DEFERRED_ACTION_GATED;
                count++;
            }
        }
    }

    bool queued = debounce_enqueue_inputs(manager, inputs, buttons, count, kinds, serials);
    if (queued)
    {
        for (int i = 0; i < count; i++)
        {
            ButtonDebounceData *data = &manager->buttons[buttons[i]];
            if (actions[i] == DEFERRED_ACTION_QUEUE_RELEASE)
            {
                /* Queued exactly once per confirm window: while the flag is
                   set the timer skips the button. The generation stamped on
                   the entry is the one its confirmation must present. */
                data->releaseQueued = true;
                data->releaseQueuedTime = now;
                data->releaseSerial = serials[i];
            }
            else if (actions[i] == DEFERRED_ACTION_WATCHDOG)
            {
                /* Cancel the gate the watchdog gave up on: a late
                   confirmation for it must not touch a newer one. */
                data->releaseSerial++;
                data->releaseQueued = false;
                data->state = BTN_STATE_IDLE;
                data->releaseWasDrag = false;
            }
            else if (actions[i] == DEFERRED_ACTION_GATED)
            {
                complete_gated_release_locked(manager, buttons[i]);
            }
        }
    }
    LeaveCriticalSection(&manager->cs);
}

/* Windows can lose a button-up while the session is locked or the machine
   is suspended: the hook sees the press, then the release goes to the
   secure desktop or never arrives. The state machine would keep the
   button held, and the target may too. Queue one up for every button the
   state machine still holds and reset its state. An extra up for a button
   that is already up produces no window message, so the batch is safe.
   The queue can be full (a hung or slow injector worker): the batch is then
   reported as deferred, the state is kept exactly as it was, and the
   release timer retries until the worker drains the queue. */
bool debounce_recover_from_lost_input(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return true;

    INPUT inputs[MOUSE_BUTTON_COUNT];
    MouseButton buttons[MOUSE_BUTTON_COUNT];
    bool recovered[MOUSE_BUTTON_COUNT] = {false};
    int count = 0;

    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        ButtonDebounceData *data = &manager->buttons[i];
        if (data->state == BTN_STATE_IDLE && !data->upGated && !data->replayInflight &&
            !data->releaseQueued)
            continue;
        DWORD flags, mouse_data;
        if (get_button_up((MouseButton)i, &flags, &mouse_data))
        {
            fill_mouse_input(&inputs[count], flags, mouse_data);
            buttons[count] = (MouseButton)i;
            recovered[i] = true;
            count++;
        }
    }

    /* Queue the batch while the button lock is held. enqueue_inputs writes
       all entries or none, so a full queue cannot split the recovery. Only
       after the whole batch is queued is the state reset: a button the state
       machine can no longer see released must not stay held, but a refused
       batch leaves the state untouched so the retry still knows what it owes
       the target. */
    bool queued = debounce_enqueue_inputs(manager, inputs, buttons, count, NULL, NULL);
    if (queued)
    {
        for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
        {
            ButtonDebounceData *data = &manager->buttons[i];
            data->state = BTN_STATE_IDLE;
            data->releaseWasDrag = false;
            /* A button that was not in the batch was never held, so its
               wheel reversal baseline is live filtering state: leave it. */
            if (recovered[i])
            {
                data->wheelDirection = 0;
                data->wheelReversalLatched = false;
            }
            data->replayInflight = false;
            data->upGated = false;
            if (data->releaseQueued)
            {
                data->releaseQueued = false;
                data->releaseSerial++;
            }
        }
        manager->recoveryPending = false;
    }
    else
    {
        manager->recoveryPending = true;
    }
    LeaveCriticalSection(&manager->cs);
    return queued;
}

void debounce_set_threshold(DebounceManager *manager, MouseButton button, uint32_t threshold_ms, uint32_t min_threshold_ms, uint32_t max_threshold_ms)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT || !manager->cs_ready)
        return;
    if (threshold_ms < min_threshold_ms || threshold_ms > max_threshold_ms)
        return;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].thresholdMs = threshold_ms;
    LeaveCriticalSection(&manager->cs);
}

void debounce_apply_preset(DebounceManager *manager, const DebouncePreset *preset)
{
    if (!manager || !preset || !manager->cs_ready)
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
    if (!manager || !preset || !manager->cs_ready)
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
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT || !manager->cs_ready)
        return;

    INPUT release = {0};
    bool have_release = false;
    bool gated = false;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].smartDragEnabled = enabled;

    /* Turning Smart Drag off must not strand a release that was already held
       back: the physical up was swallowed, so send it or the OS keeps seeing
       the button as pressed. A release that is already queued needs no
       duplicate; the worker's confirmation will end its gate. */
    if (!enabled)
    {
        if (!manager->buttons[button].releaseQueued)
            have_release = build_pending_release_locked(manager, button, &release);
        if (!have_release)
        {
            have_release = build_gated_release_locked(manager, button, &release);
            gated = have_release;
        }

        if (have_release && debounce_enqueue_inputs(manager, &release, &button, 1, NULL, NULL))
        {
            if (gated)
                complete_gated_release_locked(manager, button);
            else
                complete_pending_release_locked(manager, button);
        }
        else if (manager->buttons[button].releaseQueued)
        {
            /* The release is already queued, so there is nothing to send and
               the confirm timer must not queue it a second time: drop the
               gate, end the confirm window, and make the in-flight
               confirmation stale. */
            ButtonDebounceData *data = &manager->buttons[button];
            data->releaseQueued = false;
            data->releaseSerial++;
            if (data->state == BTN_STATE_CONFIRMING)
            {
                data->state = BTN_STATE_IDLE;
                data->releaseWasDrag = false;
            }
        }
    }
    LeaveCriticalSection(&manager->cs);
}

DebounceButtonConfig debounce_get_button_config(DebounceManager *manager, MouseButton button)
{
    DebounceButtonConfig config = {0};
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT || !manager->cs_ready)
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
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT || !manager->cs_ready)
        return;

    INPUT release = {0};
    bool have_release = false;
    bool gated = false;

    EnterCriticalSection(&manager->cs);
    manager->buttons[button].isMonitored = monitored;
    if (!monitored)
    {
        /* Turning a button off must not strand a held-back release: the
           physical up was swallowed, so send it before dropping the state or
           the OS keeps seeing the button as pressed. A release that is
           already queued needs no duplicate; the gate is cancelled below and
           its in-flight confirmation is invalidated. */
        if (!manager->buttons[button].releaseQueued)
            have_release = build_pending_release_locked(manager, button, &release);
        if (!have_release)
        {
            have_release = build_gated_release_locked(manager, button, &release);
            gated = have_release;
        }

        bool release_handled = !have_release ||
                               debounce_enqueue_inputs(manager, &release, &button, 1, NULL, NULL);
        if (release_handled)
        {
            ButtonDebounceData *data = &manager->buttons[button];
            data->state = BTN_STATE_IDLE;
            data->releaseWasDrag = false;
            data->wheelDirection = 0;
            data->wheelReversalLatched = false;
            data->replayInflight = false;
            data->upGated = false;
            if (data->releaseQueued)
            {
                /* Cancelled without a new send: make a late completion for
                   this gate stale. */
                data->releaseQueued = false;
                data->releaseSerial++;
            }
        }
        else if (gated)
        {
            /* Keep the gated release and its replay state for the timer. */
            manager->buttons[button].state = BTN_STATE_IDLE;
        }
    }
    LeaveCriticalSection(&manager->cs);
}


bool debounce_has_pending_releases(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return false;

    EnterCriticalSection(&manager->cs);
    bool pending = false;
    if (manager->recoveryPending)
        pending = true;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        /* releaseQueued counts as pending: the queued up is still owed to the
           target, and the confirm timer must stay armed to watch it. */
        if (manager->buttons[i].state == BTN_STATE_CONFIRMING ||
            manager->buttons[i].upGated ||
            manager->buttons[i].releaseQueued)
        {
            pending = true;
            break;
        }
    }
    LeaveCriticalSection(&manager->cs);
    return pending;
}

/* True while any button is mid-gesture. The review prompt uses this to wait
   for a genuinely idle moment instead of opening over a drag. */
bool debounce_any_button_active(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return false;

    EnterCriticalSection(&manager->cs);
    bool active = false;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        const ButtonDebounceData *data = &manager->buttons[i];
        if (data->state != BTN_STATE_IDLE || data->upGated || data->replayInflight)
        {
            active = true;
            break;
        }
    }
    LeaveCriticalSection(&manager->cs);
    return active;
}

uint32_t debounce_get_total_blocks(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return 0;

    EnterCriticalSection(&manager->cs);
    uint32_t total = 0;
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
        total += manager->buttons[i].blocks;
    LeaveCriticalSection(&manager->cs);
    return total;
}

uint32_t debounce_get_type_blocks(DebounceManager *manager, DebounceBlockType type)
{
    if (!manager || !manager->cs_ready || type < 0 || type >= DEBOUNCE_BLOCK_TYPE_COUNT)
        return 0;

    EnterCriticalSection(&manager->cs);
    uint32_t blocks = manager->type_blocks[type];
    LeaveCriticalSection(&manager->cs);
    return blocks;
}

/* Injection batches the queue had to drop. Diagnostic only: the shutdown log
   in Debug builds prints this so a dropped release is not silent. */
uint32_t debounce_get_dropped_batches(DebounceManager *manager)
{
    if (!manager || !manager->cs_ready)
        return 0;

    EnterCriticalSection(&manager->cs);
    uint32_t dropped = manager->droppedBatches;
    LeaveCriticalSection(&manager->cs);
    return dropped;
}

uint32_t debounce_get_button_blocks(DebounceManager *manager, MouseButton button)
{
    if (!manager || button < 0 || button >= MOUSE_BUTTON_COUNT || !manager->cs_ready)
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
    if (!manager || !manager->cs_ready)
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
    if (!manager || !manager->cs_ready)
        return;

    /* A button in the confirm window has a held-back release. Dropping the
       state without sending it leaves the OS thinking the button is down. */
    INPUT releases[MOUSE_BUTTON_COUNT] = {0};
    MouseButton release_buttons[MOUSE_BUTTON_COUNT];
    bool pending[MOUSE_BUTTON_COUNT] = {false};
    int release_count = 0;

    EnterCriticalSection(&manager->cs);
    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        /* A release that is already queued needs no duplicate and stays
           pending until the worker confirms it. A gated physical up is still
           owed to the target even in that case, so it is built below. */
        if (!manager->buttons[i].releaseQueued &&
            build_pending_release_locked(manager, (MouseButton)i, &releases[release_count]))
        {
            release_buttons[release_count] = (MouseButton)i;
            pending[i] = true;
            release_count++;
        }
        else if (build_gated_release_locked(manager, (MouseButton)i, &releases[release_count]))
        {
            release_buttons[release_count] = (MouseButton)i;
            pending[i] = true;
            release_count++;
        }
    }

    bool releases_queued = debounce_enqueue_inputs(manager, releases, release_buttons, release_count, NULL, NULL);

    for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
    {
        manager->buttons[i].blocks = 0;

        /* A release that could not be queued stays reachable by the timer.
           Everything else can return to IDLE; BLOCKED still needs its up. */
        if (pending[i] && !releases_queued)
            continue;

        /* A press already blocked as bounce has not seen its up yet. Clearing
           BLOCKED here would let that up through as a release the target never
           saw a press for, so keep BLOCKED and let it swallow the up. */
        if (manager->buttons[i].state != BTN_STATE_BLOCKED)
            manager->buttons[i].state = BTN_STATE_IDLE;
        manager->buttons[i].releaseWasDrag = false;
        manager->buttons[i].wheelDirection = 0;
        manager->buttons[i].wheelReversalLatched = false;
        manager->buttons[i].replayInflight = false;
        manager->buttons[i].upGated = false;
        if (manager->buttons[i].releaseQueued)
        {
            /* Cancelled without a new send: make a late completion for this
               gate stale. */
            manager->buttons[i].releaseQueued = false;
            manager->buttons[i].releaseSerial++;
        }
    }
    /* The type counters mirror the per-button counters, so they are cleared
       with them. Cumulative history lives outside the debouncer. */
    memset(manager->type_blocks, 0, sizeof(manager->type_blocks));
    LeaveCriticalSection(&manager->cs);
}
