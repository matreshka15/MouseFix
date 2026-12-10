#include "shell_worker.h"

#include <string.h>

/* Drain the queue in batches, run them in submit order, then check for stop.
   The batch buffer is a local so the lock is never held while the executor
   (a Shell call) blocks. */
static DWORD WINAPI shell_worker_thread(LPVOID parameter)
{
    ShellWorker *worker = (ShellWorker *)parameter;
    ShellJob batch[SHELL_WORKER_QUEUE_CAP];

    for (;;)
    {
        int count;
        WaitForSingleObject(worker->event, INFINITE);
        EnterCriticalSection(&worker->cs);
        count = worker->count;
        if (count > 0)
            memcpy(batch, worker->queue, (size_t)count * sizeof(ShellJob));
        worker->count = 0;
        LeaveCriticalSection(&worker->cs);
        for (int i = 0; i < count; i++)
            worker->executor(worker->context, &batch[i]);
        if (worker->stop)
            break;
    }
    return 0;
}

bool shell_worker_init(ShellWorker *worker, ShellJobExecutor executor, void *context)
{
    if (!worker || !executor)
        return false;

    memset(worker, 0, sizeof(*worker));
    worker->executor = executor;
    worker->context = context;

    InitializeCriticalSection(&worker->cs);
    worker->cs_ready = true;

    worker->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!worker->event)
    {
        DeleteCriticalSection(&worker->cs);
        worker->cs_ready = false;
        return false;
    }

    worker->thread = CreateThread(NULL, 0, shell_worker_thread, worker, 0, NULL);
    if (!worker->thread)
    {
        CloseHandle(worker->event);
        worker->event = NULL;
        DeleteCriticalSection(&worker->cs);
        worker->cs_ready = false;
        return false;
    }

    worker->started = true;
    return true;
}

bool shell_worker_submit(ShellWorker *worker, const ShellJob *job)
{
    bool queued = false;

    if (!worker || !job || !worker->started || worker->stop)
        return false;

    EnterCriticalSection(&worker->cs);
    if (worker->count < SHELL_WORKER_QUEUE_CAP)
    {
        worker->queue[worker->count] = *job;
        worker->count++;
        if (SetEvent(worker->event))
            queued = true;
        else
            worker->count--;
    }
    LeaveCriticalSection(&worker->cs);

    return queued;
}

bool shell_worker_stop(ShellWorker *worker, DWORD timeout_ms)
{
    if (!worker || !worker->started)
        return true;

    InterlockedExchange(&worker->stop, 1);
    SetEvent(worker->event);

    if (WaitForSingleObject(worker->thread, timeout_ms) != WAIT_OBJECT_0)
        return false;

    CloseHandle(worker->thread);
    worker->thread = NULL;
    CloseHandle(worker->event);
    worker->event = NULL;
    DeleteCriticalSection(&worker->cs);
    worker->cs_ready = false;
    worker->started = false;
    return true;
}
