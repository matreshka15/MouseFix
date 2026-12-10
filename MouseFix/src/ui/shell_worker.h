#pragma once

#include <stdbool.h>
#include <windows.h>

/* Single worker thread for Shell calls (tray notify + ShellExecuteW). The UI
   thread only copies a job into the queue and signals the thread; it never
   waits for the Shell. Jobs run in submit order on the worker thread. */

#define SHELL_WORKER_QUEUE_CAP 16
#define SHELL_TEXT_CAP 256

typedef enum
{
    SHELL_JOB_TRAY_ADD = 0,
    SHELL_JOB_TRAY_RESTORE,
    SHELL_JOB_TRAY_REMOVE,
    SHELL_JOB_TRAY_TOOLTIP,
    SHELL_JOB_BALLOON,
    SHELL_JOB_OPEN_URL
} ShellJobKind;

typedef struct
{
    ShellJobKind kind;
    UINT nim_message;
    DWORD balloon_flags;
    int tag;
    wchar_t a[SHELL_TEXT_CAP];
    wchar_t b[SHELL_TEXT_CAP];
} ShellJob;

typedef void (*ShellJobExecutor)(void *context, const ShellJob *job);

typedef struct
{
    CRITICAL_SECTION cs;
    HANDLE event;
    HANDLE thread;
    volatile LONG stop;
    ShellJob queue[SHELL_WORKER_QUEUE_CAP];
    int count;
    bool cs_ready;
    bool started;
    ShellJobExecutor executor;
    void *context;
} ShellWorker;

/* Start the worker thread. The executor runs on that thread for every job;
   the context pointer is passed through unchanged. The struct must be
   zero-initialized before the first call; re-initializing a started worker is
   rejected (stop it first). */
bool shell_worker_init(ShellWorker *worker, ShellJobExecutor executor, void *context);

/* Queue a job. Call from one thread only (the UI thread), the same thread that
   calls shell_worker_stop. Never blocks on the Shell; false when the queue is
   full or the worker is not running. */
bool shell_worker_submit(ShellWorker *worker, const ShellJob *job);

/* Drain every job queued before the stop, then join the worker thread. On
   success the handles and the critical section are released and true is
   returned. On timeout nothing is released, the worker keeps winding down,
   and false is returned. */
bool shell_worker_stop(ShellWorker *worker, DWORD timeout_ms);
