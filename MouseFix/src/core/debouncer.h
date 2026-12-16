#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <windows.h>
#include "mouse_hook.h"
#include "input_target.h"
#include "time_manager.h"

/* Default thresholds in ms, ordered like MouseButton (Left/Right/Middle/X1/X2/Wheel).
   This is the single source of truth for the fresh-install defaults: debounce_init
   applies them and DEBOUNCE_PRESETS[DEBOUNCE_PRESET_DEFAULT] expands the same
   initializer. */
#define DEBOUNCE_DEFAULT_THRESHOLDS {50, 50, 50, 50, 50, 30}

/* Threshold sets offered by the tray menu. The default expands the same
   initializer as DEBOUNCE_DEFAULT_THRESHOLDS, so the fresh-install values
   exist in exactly one place. */
typedef struct
{
    uint32_t left;
    uint32_t right;
    uint32_t middle;
    uint32_t x1;
    uint32_t x2;
    uint32_t wheel;
} DebouncePreset;

typedef enum
{
    DEBOUNCE_PRESET_DEFAULT = 0,
    DEBOUNCE_PRESET_OFFICE,
    DEBOUNCE_PRESET_STRICT,
    DEBOUNCE_PRESET_COUNT
} DebouncePresetId;

extern const DebouncePreset DEBOUNCE_PRESETS[DEBOUNCE_PRESET_COUNT];

/* Why a blocked event was blocked. Every event that increments a button's
   blocks count is attributed to exactly one type, so the three type counters
   always sum to the same total as the per-button counters. The order is fixed
   and shared with UiDiagnostics.type_counts: bounce, drag, wheel. */
typedef enum
{
    DEBOUNCE_BLOCK_BOUNCE = 0,
    DEBOUNCE_BLOCK_DRAG,
    DEBOUNCE_BLOCK_WHEEL,
    DEBOUNCE_BLOCK_TYPE_COUNT
} DebounceBlockType;

/* Button state for Smart Drag state machine */
typedef enum
{
    BTN_STATE_IDLE = 0,
    BTN_STATE_PRESSED,
    BTN_STATE_CONFIRMING,
    BTN_STATE_BLOCKED
} ButtonState;

/* Per-button debounce data, aligned to cache line */
typedef struct
{
    uint64_t previousTime;
    uint64_t downTime;
    uint64_t confirmStartTime;
    POINT downPoint;
    uint32_t thresholdMs;
    uint32_t blocks;
    int32_t wheelDirection;
    /* The last reversal inside the wheel threshold was blocked. The next wheel
       event must follow the user again (a second reverse notch, or a step back
       to the original direction) instead of being swallowed too. */
    bool wheelReversalLatched;
    ButtonState state;
    bool isMonitored;
    bool smartDragEnabled;
    bool releaseWasDrag;
    /* A replayed up+down batch is queued or being sent. While it is in
       flight, a physical up must wait behind it or the target sees the
       events out of order and the button looks held. */
    bool replayInflight;
    uint64_t gatedUpTime;
    bool upGated;
    /* The confirm timer queued this button's held-back release and the
       injector worker has not confirmed it yet. The button stays in
       CONFIRMING (or PRESSED, if a new press arrives) until the worker
       reports the release was sent, so a replay queued meanwhile cannot
       overtake it. */
    bool releaseQueued;
    uint64_t releaseQueuedTime;
    /* Generation of the gate above, stamped on the queued entry. A forced
       reset bumps it so a confirmation for an aborted gate cannot clear a
       newer one (or reset its state) when the stalled SendInput finally
       completes. */
    uint32_t releaseSerial;
} __declspec(align(64)) ButtonDebounceData;

/* Cap on pending injected events. Only a drag release plus a replayed press
   can be in flight at once; the rest of the room is slack. */
#define DEBOUNCE_INJECT_QUEUE_CAP 16

/* How long a queued held-back release may wait for the injector worker to
   confirm it before the confirm timer re-sends the up and gives up on the
   gate. Only a hung SendInput can hit this; the normal wait is a few ms. */
#define DEBOUNCE_RELEASE_CONFIRM_TIMEOUT_MS 1000

/* What completing an injected entry means for the button. The replay's final
   press ends the replay; a held-back release confirmation clears the release
   gate. */
typedef enum
{
    DEBOUNCE_INJECT_NORMAL = 0,
    DEBOUNCE_INJECT_REPLAY_END,
    DEBOUNCE_INJECT_PENDING_RELEASE
} DebounceInjectKind;

/* One queued injected event plus the button it belongs to, so a failed
   injection can reset exactly that button's state. */
typedef struct
{
    INPUT input;
    MouseButton button;
    /* DEBOUNCE_INJECT_REPLAY_END on the replayed press: sending this entry
       ends the replay. DEBOUNCE_INJECT_PENDING_RELEASE marks the held-back
       release whose confirmation clears the release gate. */
    DebounceInjectKind kind;
    /* Generation of the gate this entry confirms; meaningful for
       DEBOUNCE_INJECT_PENDING_RELEASE and 0 for every other kind. */
    uint32_t release_serial;
    /* This entry is the compensating UP queued after a failed batch. A failed
       compensation is not compensated again: SendInput stays refused while an
       elevated window is foreground, so retrying would feed itself. */
    bool compensation;
} DebounceInjectEntry;

/* One button's settings, read under the manager lock. The UI and the
   persistence layer use this instead of touching ButtonDebounceData directly. */
typedef struct
{
    uint32_t threshold_ms;
    bool monitored;
    bool smart_drag_enabled;
} DebounceButtonConfig;

/* Called only when Smart Drag is about to hold a physical release. False means
   the release must pass through because the foreground target cannot receive
   injected input. */
typedef bool (*DebounceInjectionGate)(LONG screen_x, LONG screen_y);

/* Debounce manager */
typedef struct
{
    ButtonDebounceData buttons[MOUSE_BUTTON_COUNT];
    CRITICAL_SECTION cs;

    /* Shared with the mouse hook so production timestamps come from one QPC
       source; NULL falls back to GetTickCount64()*1000. */
    const TimeManager *time_source;

    /* Unit tests drive the deferred-release timer from a fixed clock instead
       of racing the real one. Production leaves use_test_time false. */
    uint64_t test_time_us;
    bool use_test_time;

    /* Session-only block counts per protection type. They mirror the sum of
       buttons[].blocks and are zeroed by debounce_reset_statistics; never
       persisted. Indexed by DebounceBlockType. */
    uint32_t type_blocks[DEBOUNCE_BLOCK_TYPE_COUNT];

    /* A recovery batch the inject queue refused. The release timer retries it
       on every tick until it is queued; UI thread only. */
    bool recoveryPending;

    /* Injected input is sent from this thread, never from the hook callback:
       SendInput on the hook thread deadlocks the whole input queue. The
       function pointer is swappable so the unit test can stub SendInput. */
    CRITICAL_SECTION inject_cs;
    HANDLE inject_event;
    HANDLE inject_thread;
    volatile LONG inject_stop;
    int inject_count;
    uint32_t droppedBatches;
    DebounceInjectEntry inject_queue[DEBOUNCE_INJECT_QUEUE_CAP];
    UINT (WINAPI *send_input)(UINT, LPINPUT, int);
    DebounceInjectionGate can_inject_to_target;

    /* Set once the matching CRITICAL_SECTION is initialized, so cleanup is
       safe to call after a partial init failure. */
    bool cs_ready;
    bool inject_cs_ready;
} __declspec(align(64)) DebounceManager;

bool debounce_init(DebounceManager *manager);
/* Point the debouncer at the shared time source used by the hook. A NULL
   source falls back to GetTickCount64()*1000; unit tests leave it unset and
   drive debounce_get_timestamp from test_time_us instead. */
void debounce_set_time_source(DebounceManager *manager, const TimeManager *time_source);
void debounce_cleanup(DebounceManager *manager);
bool debounce_stop(DebounceManager *manager, DWORD timeout_ms);
void debounce_flush_all_ups(DebounceManager *manager);
/* The desktop can come back with buttons the state machine still holds:
   the release happened while the session was locked, on the secure
   desktop, or during suspend. Queue one up for every held button and
   reset the state so nothing is stuck down after unlock or resume.
   Returns true when the whole batch of recovery UPs was queued and the
   state was reset. False means the inject queue refused it: the state is
   kept untouched and recoveryPending is set so the release timer retries
   the batch until the worker drains the queue. */
bool debounce_recover_from_lost_input(DebounceManager *manager);
bool debounce_process_event(DebounceManager *manager, const MouseEvent *event);
void debounce_set_smart_drag(DebounceManager *manager, MouseButton button, bool enabled);
DebounceButtonConfig debounce_get_button_config(DebounceManager *manager, MouseButton button);
void debounce_set_threshold(DebounceManager *manager, MouseButton button, uint32_t threshold_ms, uint32_t min_threshold_ms, uint32_t max_threshold_ms);
void debounce_apply_preset(DebounceManager *manager, const DebouncePreset *preset);
bool debounce_matches_preset(DebounceManager *manager, const DebouncePreset *preset);
void debounce_set_monitored(DebounceManager *manager, MouseButton button, bool monitored);
uint32_t debounce_get_total_blocks(DebounceManager *manager);
/* Session-only count of blocked events attributed to one protection type. */
uint32_t debounce_get_type_blocks(DebounceManager *manager, DebounceBlockType type);
/* Injection batches the queue had to drop (full queue or a target that cannot
   receive injected input). Printed by the Debug shutdown log. */
uint32_t debounce_get_dropped_batches(DebounceManager *manager);
uint32_t debounce_get_button_blocks(DebounceManager *manager, MouseButton button);
const char *debounce_get_button_name(MouseButton button);
bool debounce_is_any_monitored(DebounceManager *manager);
void debounce_reset_statistics(DebounceManager *manager);
void debounce_check_deferred_releases(DebounceManager *manager);
bool debounce_has_pending_releases(DebounceManager *manager);
/* True while any button is mid-gesture: not IDLE, or holding a gated release
   or a replay. The review prompt waits for false so it never interrupts. */
bool debounce_any_button_active(DebounceManager *manager);
/* Send one queued batch. On failure it resets every affected button and
   queues one compensating UP per button so the target cannot be left holding
   a button whose release was swallowed. A PENDING_RELEASE entry whose
   generation is no longer current is stale and is left alone, and a
   compensation entry is never compensated again (no retry loop). */
bool debounce_inject_events(DebounceManager *manager, const DebounceInjectEntry *batch, int count);
/* Finish one injected batch: the worker and the unit tests share this so both
   apply the same replay-inflight, queued-release-gate and failure-reset
   rules. Takes the lock. */
void debounce_complete_injection(DebounceManager *manager, const DebounceInjectEntry *batch, int count, bool ok);
uint64_t debounce_get_timestamp(DebounceManager *manager);
