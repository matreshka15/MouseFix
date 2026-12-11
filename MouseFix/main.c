#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "Wtsapi32.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#define STRICT
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <Windowsx.h>
#include <Commctrl.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include <stdlib.h>
#include <Strsafe.h>
#include <stdio.h>
#include "resource.h"
#include "menu_ids.h"
#include "version.h"

// Include modular headers
#include "src/core/mouse_hook.h"
#include "src/core/debouncer.h"
#include "src/core/settings_migration.h"
#include "src/core/time_manager.h"
#include "src/ui/tray_icon.h"
#include "src/ui/shell_worker.h"
#include "src/ui/about_window.h"
#include "src/ui/context_menu.h"
#include "src/ui/stats_window.h"
#include "src/ui/ui_format.h"
#include "src/ui/ui_geometry.h"
#include "src/ui/ui_theme.h"
#include "src/utils/logger.h"
#include "src/utils/localization.h"
#include "src/utils/store_license.h"
#include "src/utils/counter_accumulator.h"
#include "src/utils/settings_store.h"
#include "src/utils/review_gate.h"

// Global application state
typedef struct
{
	HINSTANCE hInstance;
	HWND hWnd;
	HANDLE mutex;

	// Modules
	MouseHookManager mouse_hook;
	DebounceManager debounce;
	TimeManager time_manager;
	TrayIconManager tray_icon;
	ContextMenuManager context_menu;
	Logger logger;

	// Tray and Shell work runs on shell_worker, never on the hook thread: a
	// synchronous Shell call there would freeze global mouse input. The worker
	// owns tray_icon after tray_icon_init; the UI thread only submits jobs and
	// tracks the outcome below.
	ShellWorker shell_worker;
	bool shell_worker_ready;
	bool tray_added;
	UINT taskbar_created_msg;      // Explorer's restart broadcast, cached on the UI thread

	// First failure during setup, shown once the window cannot be created.
	LocId init_error;
	DWORD init_error_code;

	// The tray may not be ready yet when the app starts with Windows;
	// retry adding the icon instead of exiting.
	bool tray_retry_pending;
	bool first_run_hint_pending;
	bool release_timer_active;     // the 15ms release timer is running; do not reset it per event

	// Set only when InitializeApp got all the way through. A failed setup
	// still cleans up on WM_DESTROY but must not post WM_QUIT: wWinMain is
	// about to show the reason.
	bool initialized;

	// Store license and review state, filled in asynchronously at startup.
	StoreLicenseInfo license;
	StoreQueryWatch license_watch;  // the startup query, pending until answered or timed out
	HANDLE license_thread;
	uint64_t cumulative_blocks;    // filtered clicks, survives "Reset session stats"
	uint64_t last_seen_blocks;     // debouncer total at the last sample
	bool review_prompted;          // persisted, shown once ever
	bool review_shown_this_run;    // guard against a double prompt in one run
	// Reaching the block threshold only marks the prompt as owed; the retry
	// timer shows it once the user is idle, never from the hook callback.
	bool review_due;
	int modal_depth;               // open menus/dialogs: the prompt waits
	bool trial_expired_notified;   // persisted, one balloon only
	bool trial_expired_pending;    // balloon still owed; retried once the tray is up
	bool settings_read_failed;     // warn once the tray is available

	// Unlock/resume notifications: a release can be lost while the session
	// is locked or the machine is suspended, so the held-button state has
	// to be recovered when the desktop comes back.
	bool session_notification;

	// Teardown runs from WM_ENDSESSION, WM_DESTROY and the wWinMain error
	// path; only the first caller does the work.
	bool shut_down;
} AppState;

typedef enum
{
	SETTINGS_LOAD_OK,
	SETTINGS_LOAD_FIRST_RUN,
	SETTINGS_LOAD_ERROR
} SettingsLoadStatus;

// What the single-instance hand-off did. A launch that catches an exiting copy
// must be able to fall through to normal startup, so the result distinguishes
// "the old copy is still running" from "the old process ended and this one now
// owns the mutex". INSTANCE_REPORTED means the specific reason was already
// shown, so wWinMain must not add the generic mutex error box on top.
typedef enum
{
	INSTANCE_ACTIVATED, // the old copy got the "already running" balloon
	INSTANCE_ACQUIRED,  // the old copy exited; g_app.mutex is ours now
	INSTANCE_FAILED,    // the mutex could not be created for another reason
	INSTANCE_REPORTED   // the reason was already shown; do not add a box
} InstanceResult;

static AppState g_app = {0};

// Constants
#define MUTEX_GUID L"{05B95384-625D-491A-A326-94758957C021}"
/* A second launch retries this long for a copy that is on its way out: the old
   process keeps the mutex until the very end of wWinMain even though it
   destroys its window earlier. A normal exit spends up to a second on the
   license thread, up to two more on a stuck injector and up to one on the
   shell worker; 20 x 250 ms = 5 s covers that ~4 s worst case with about
   one second to spare. */
#define INSTANCE_RETRY_ATTEMPTS 20
#define INSTANCE_RETRY_DELAY_MS 250
#define INPUT_BOX_CLASS_NAME L"InputBoxClass"
#define INPUT_BOX_PROMPT_BUFFER_SIZE 128
#define INPUT_BOX_INPUT_BUFFER_SIZE 32
#define INPUT_BOX_ERROR_BUFFER_SIZE 1024
#define THRESHOLD_MIN_VALUE 1
#define THRESHOLD_MAX_VALUE 200
#define REG_SETTINGS_KEY L"Software\\MouseFix"
#define WINDOW_CLASS_NAME L"MouseDebouncerWndClass"
#define STORE_PAGE_URL L"https://apps.microsoft.com/detail/9PD5WFXK17TT"
#define TRIAL_PURCHASE_URL L"ms-windows-store://pdp/?ProductId=9PD5WFXK17TT"
#define REVIEW_URL L"ms-windows-store://review/?ProductId=9PD5WFXK17TT"
#define LICENSE_STARTUP_QUERY_TIMEOUT_MS 15000

// Balloon identity: the worker posts the tag back with the result so only a
// balloon that really showed counts (finding #12). Tag 0 is a balloon whose
// display is not persisted anywhere.
#define BALLOON_TAG_NONE 0
#define BALLOON_TAG_FIRST_RUN 1
#define BALLOON_TAG_TRIAL_EXPIRED 2
#define BALLOON_TAG_ALREADY_RUNNING 3
#define BALLOON_TAG_ABOUT_COPY 4

// Function declarations
static LRESULT CALLBACK WindowProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);
static LRESULT CALLBACK OnMouseHookCallback(const MouseEvent *event, void *user_data);
static bool RegisterInvisibleClass(const HINSTANCE hInstance);
static bool InitializeApp(void);
static void ShutdownApp(void);
static void ShutdownAppInternal(bool ending_session);
static InstanceResult ActivateExistingInstance(void);
static void ShowContextMenu(const HWND hWnd, const int x, const int y);
static void ShowAboutDialog(void);
static void ShowStatsWindow(void);
static void CaptureStatsSnapshot(StatsSnapshot *out);
static bool ResetStatistics(void *ctx, StatsSnapshot *next);
static void CopyDiagnosticsText(void);
static void CDECL ShowErrorMessageBox(LPCWSTR message, ...);
static void ToggleEnableAll(void);
static void ToggleButton(MouseButton button);
static void ToggleWheel(void);
static void ToggleSmartDrag(MouseButton button);
static void ApplyPreset(const DebouncePreset *preset);
static void SetButtonThreshold(MouseButton button, int threshold_ms);
static bool InputBox(LPCWSTR prompt, LPWSTR buffer, int buffer_size, int initial_value, int min_value, int max_value);
static void MaybeShowFirstRunHint(void);
static void MaybeShowSettingsReadError(void);
static void MaybeShowTrialExpiredHint(void);
static void RequestTrayAdd(bool restore);
static void RequestTrayRemove(void);
static void RequestTooltip(LocId text);
static LocId CurrentTooltipId(void);
static void RequestBalloon(int tag, LocId title, LocId text, DWORD flags);
static void RequestOpenUrl(LPCWSTR url);
static void HandleShellResult(WPARAM kind, LPARAM packed);
static bool RunShellJob(const ShellJob *job);
static void ExecuteShellJob(void *context, const ShellJob *job);
static bool SaveSettings(void);
static void SaveSettingsFromUi(void);
static SettingsLoadStatus LoadSettingsStatus(void);
static DWORD WINAPI LicenseQueryThread(LPVOID param);
static void RequestLicenseQuery(void);
static void MaybeShowReviewPrompt(void);
static bool ShowReviewPrompt(void);
static void OpenReviewPage(void);
static void OpenTrialPurchasePage(void);
static void AccumulateCumulativeBlocks(void);
static void ArmReleaseTimer(void);

// Arm the deferred-release timer. SetTimer with the same id restarts the
// countdown, so only arm it when it is not already running; otherwise a
// continuous stream of events could keep pushing the release back. Nothing
// is armed while no release is pending, so an idle input stream cannot keep
// a 15ms timer firing for nothing.
static void ArmReleaseTimer(void)
{
	if (!g_app.release_timer_active && g_app.hWnd &&
		debounce_has_pending_releases(&g_app.debounce))
	{
		if (SetTimer(g_app.hWnd, 1, 15, NULL))
			g_app.release_timer_active = true;
	}
}

// Mouse hook callback
static LRESULT CALLBACK OnMouseHookCallback(const MouseEvent *event, void *user_data)
{
	AppState *app = (AppState *)user_data;

	// Trial over and not purchased: filter nothing, pass every event through.
	if (app->license.state == STORE_LICENSE_EXPIRED)
		return 0;

	// Process event directly - avoid creating intermediate structure
	bool blocked = debounce_process_event(&app->debounce, event);

	// A release may now be held back for confirmation, or a deferred recovery
	// batch may still need retrying: make sure the timer that flushes it is
	// running.
	ArmReleaseTimer();

	if (blocked)
		AccumulateCumulativeBlocks();

	// Non-zero means "block it"; the hook procedure calls CallNextHookEx
	// with the original arguments.
	return blocked ? 1 : 0;
}

// Initialize application
static bool InitializeApp(void)
{
#ifndef NDEBUG
	// Initialize logger (only in Debug mode)
	if (!logger_init(&g_app.logger, LOG_LEVEL_INFO, "mouse_debouncer.log"))
	{
		MessageBox(NULL, loc_str(LOC_ERR_LOGGER_INIT), loc_str(LOC_ERROR_TITLE), MB_OK | MB_ICONERROR);
		return false;
	}

	LOG_INFO(&g_app.logger, "MouseFix starting...");
#endif

	// Initialize time manager
	if (!time_manager_init(&g_app.time_manager))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to initialize time manager");
#endif
		g_app.init_error = LOC_ERR_INIT;
		g_app.init_error_code = GetLastError();
		return false;
	}

	// Initialize debounce manager
	if (!debounce_init(&g_app.debounce))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to initialize debounce manager");
#endif
		g_app.init_error = LOC_ERR_INIT;
		g_app.init_error_code = GetLastError();
		return false;
	}
	// Share the time manager with the debouncer so both read the same clock.
	debounce_set_time_source(&g_app.debounce, &g_app.time_manager);

	// Load saved settings; debounce_init filled in the defaults for any missing value.
	SettingsLoadStatus settings_status = LoadSettingsStatus();
	bool first_run = settings_status == SETTINGS_LOAD_FIRST_RUN;
	g_app.settings_read_failed = settings_status == SETTINGS_LOAD_ERROR;

	// Initialize tray icon. Only the data lives on the UI thread: once the
	// shell worker is running, every tray call happens on that worker.
	if (!tray_icon_init(&g_app.tray_icon, g_app.hWnd, g_app.hInstance, IDI_NOTIFYICON))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to initialize tray icon");
#endif
		g_app.init_error = LOC_ERR_INIT;
		g_app.init_error_code = GetLastError();
		return false;
	}
	// Cache the broadcast now: after the worker starts, the manager belongs to
	// the worker and the UI thread must not read it.
	g_app.taskbar_created_msg = g_app.tray_icon.taskbar_created_msg;

	// Start the worker that owns the tray icon and every Shell call, then ask
	// it to add the icon. The notification area may still be starting when this
	// app launches at login, so the result handler keeps retrying instead of
	// exiting, and the hints below wait for a real success.
	if (!shell_worker_init(&g_app.shell_worker, ExecuteShellJob, &g_app))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to start shell worker");
#endif
		g_app.init_error = LOC_ERR_INIT;
		g_app.init_error_code = GetLastError();
		return false;
	}
	g_app.shell_worker_ready = true;

	g_app.first_run_hint_pending = first_run;
	RequestTrayAdd(false);

	// Query the Store license on a worker thread; it posts back when done.
	RequestLicenseQuery();

	// Ask for unlock/resume notifications. A release that lands on the
	// secure desktop or is dropped across a suspend never reaches the hook,
	// so the button state is recovered when the desktop comes back. Losing
	// the registration only loses that recovery, never the app.
	g_app.session_notification =
		WTSRegisterSessionNotification(g_app.hWnd, NOTIFY_FOR_THIS_SESSION) != 0;
#ifndef NDEBUG
	if (!g_app.session_notification)
		LOG_ERROR(&g_app.logger, "Failed to register session notifications");
#endif

	// Initialize the mouse hook last. Installing it is the point after which
	// this thread must never block: the system waits on it for every low-level
	// mouse event, so all tray/Shell calls already belong to the worker above.
	if (!mouse_hook_init(&g_app.mouse_hook, OnMouseHookCallback, &g_app))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to initialize mouse hook");
#endif
		g_app.init_error = LOC_ERR_HOOK;
		g_app.init_error_code = GetLastError();
		goto fail;
	}

	// Give the hook the shared time source (microseconds)
	g_app.mouse_hook.time_manager = &g_app.time_manager;

	if (!mouse_hook_install(&g_app.mouse_hook))
	{
#ifndef NDEBUG
		LOG_ERROR(&g_app.logger, "Failed to install mouse hook");
#endif
		g_app.init_error = LOC_ERR_HOOK;
		g_app.init_error_code = GetLastError();
		goto fail;
	}

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Mouse hook installed successfully");
#endif

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Application initialized successfully");
#endif
	// The deferred-release timer is started on demand from the hook callback
	// whenever a release is held back, and stopped once none are pending.
	g_app.initialized = true;
	return true;

fail:
	// The caller reports the failure and tears the window down. Stop the
	// worker here so its thread is joined before the error box pumps messages.
	// The icon may already be in the tray: queue its removal first so the stop
	// drains that job.
	RequestTrayRemove();
	shell_worker_stop(&g_app.shell_worker, 200);
	g_app.shell_worker_ready = false;
	return false;
}

// Runs on the shell worker thread. Every tray/Shell call lives here, so the
// UI thread (which owns the low-level mouse hook) never blocks on the Shell.
// Returns true only when the Shell call really succeeded.
static bool RunShellJob(const ShellJob *job)
{
	switch (job->kind)
	{
	case SHELL_JOB_TRAY_ADD:
		return tray_icon_add(&g_app.tray_icon);
	case SHELL_JOB_TRAY_RESTORE:
		return tray_icon_restore(&g_app.tray_icon);
	case SHELL_JOB_TRAY_REMOVE:
		tray_icon_remove(&g_app.tray_icon);
		// Removal has no useful failure signal; report success so the result
		// handler does not mistake it for a tray problem.
		return true;
	case SHELL_JOB_TRAY_TOOLTIP:
		return tray_icon_set_tooltip(&g_app.tray_icon, job->a);
	case SHELL_JOB_BALLOON:
		return tray_icon_show_balloon(&g_app.tray_icon, job->a, job->b,
									  job->balloon_flags);
	case SHELL_JOB_OPEN_URL:
	{
		HINSTANCE result = ShellExecuteW(g_app.hWnd, L"open", job->a, NULL, NULL,
										 SW_SHOWNORMAL);
		return (INT_PTR)result > 32;
	}
	}

	return false;
}

// ShellJobExecutor: runs on the worker thread and posts the outcome back to
// the UI thread. The tag rides in the high bits of lParam so a balloon result
// says which hint it was; a result the UI thread cannot receive (window gone)
// is simply dropped.
static void ExecuteShellJob(void *context, const ShellJob *job)
{
	(void)context;
	bool ok = RunShellJob(job);
	if (g_app.hWnd && IsWindow(g_app.hWnd))
	{
		PostMessageW(g_app.hWnd, WM_MOUSEFIX_SHELL_RESULT,
					 (WPARAM)job->kind,
					 (LPARAM)((ok ? 1u : 0u) | ((unsigned)job->tag << 8)));
	}
}

// Queue a tray add/restore. The result comes back through HandleShellResult:
// success owns the tooltip and the pending hints, failure arms the retry timer.
static void RequestTrayAdd(bool restore)
{
	ShellJob job = {0};
	job.kind = restore ? SHELL_JOB_TRAY_RESTORE : SHELL_JOB_TRAY_ADD;
	if (shell_worker_submit(&g_app.shell_worker, &job))
		return;

	// Nothing can report this attempt back (worker stopped or queue full), so
	// fall into the same retry path the failed call would have used.
	g_app.tray_retry_pending = true;
	SetTimer(g_app.hWnd, 2, 2000, NULL);
}

// Remove the icon at teardown. The worker drains this job before it joins.
static void RequestTrayRemove(void)
{
	ShellJob job = {0};
	job.kind = SHELL_JOB_TRAY_REMOVE;
	if (!shell_worker_submit(&g_app.shell_worker, &job))
		OutputDebugStringW(L"MouseFix: tray remove submit failed\n");
}

// The tray copy follows the license state: an expired trial says so and
// points at the Store, everything else keeps the neutral hint.
static LocId CurrentTooltipId(void)
{
	return g_app.license.state == STORE_LICENSE_EXPIRED ? LOC_TOOLTIP_TRIAL_ENDED
												          : LOC_TOOLTIP;
}

static void RequestTooltip(LocId text)
{
	ShellJob job = {0};
	job.kind = SHELL_JOB_TRAY_TOOLTIP;
	// Resolve the text on the UI thread; the job carries its own copy so the
	// worker never depends on localization state.
	StringCchCopyW(job.a, ARRAYSIZE(job.a), loc_str(text));
	shell_worker_submit(&g_app.shell_worker, &job);
}

static void RequestBalloon(int tag, LocId title, LocId text, DWORD flags)
{
	ShellJob job = {0};
	job.kind = SHELL_JOB_BALLOON;
	job.tag = tag;
	job.balloon_flags = flags;
	StringCchCopyW(job.a, ARRAYSIZE(job.a), loc_str(title));
	StringCchCopyW(job.b, ARRAYSIZE(job.b), loc_str(text));
	shell_worker_submit(&g_app.shell_worker, &job);
}

// Links leave the machine only after the person chooses one; the Shell call
// itself runs on the worker. A failed open reports through HandleShellResult.
static void RequestOpenUrl(LPCWSTR url)
{
	ShellJob job = {0};
	job.kind = SHELL_JOB_OPEN_URL;
	StringCchCopyW(job.a, ARRAYSIZE(job.a), url);
	// A queued job reports its own failure; a job that could not even be
	// queued has no result coming, so report the same error here.
	if (!shell_worker_submit(&g_app.shell_worker, &job))
		ShowErrorMessageBox(loc_str(LOC_LINK_OPEN_FAILED));
}

// Show the first-run hint once the worker confirmed the icon is in the tray.
// The hint is persisted only when the balloon result comes back successful
// (finding #12). Only an MSIX run gets the "starts with Windows" copy: a
// source/portable run has no StartupTask and must be told about the startup
// folder instead.
static void MaybeShowFirstRunHint(void)
{
	if (!g_app.first_run_hint_pending || !g_app.tray_added)
		return;

	RequestBalloon(BALLOON_TAG_FIRST_RUN, LOC_FIRST_RUN_TITLE,
				   store_license_has_package_identity()
					   ? LOC_FIRST_RUN_TEXT
					   : LOC_FIRST_RUN_TEXT_PORTABLE,
				   NIIF_INFO);
}

static void MaybeShowSettingsReadError(void)
{
	if (!g_app.settings_read_failed || !g_app.tray_added)
		return;

	// This warning is not persisted, so it is done once it was submitted.
	RequestBalloon(BALLOON_TAG_NONE, LOC_SETTINGS_READ_FAILED_TITLE,
				   LOC_SETTINGS_READ_FAILED_TEXT, NIIF_WARNING);
	g_app.settings_read_failed = false;
}

// The tray may not be ready when the license answers (logon, Explorer restart).
// The hint stays pending until the worker reports a balloon that really showed,
// so a swallowed balloon is not lost forever.
static void MaybeShowTrialExpiredHint(void)
{
	if (!g_app.trial_expired_pending || !g_app.tray_added)
		return;

	RequestBalloon(BALLOON_TAG_TRIAL_EXPIRED, LOC_TRIAL_EXPIRED_TITLE,
				   LOC_TRIAL_EXPIRED_TEXT, NIIF_WARNING);
}

// The worker posts one of these for every job, on the UI thread. Only a result
// that actually succeeded may persist a hint (finding #12); a failed tray add
// stays on the retry timer.
static void HandleShellResult(WPARAM kind, LPARAM packed)
{
	// Teardown already released the debouncer and the tray; a late result must
	// not touch them again.
	if (g_app.shut_down)
		return;

	unsigned result = (unsigned)packed;
	bool ok = (result & 1u) != 0;
	int tag = (int)(result >> 8);

	switch ((ShellJobKind)kind)
	{
	case SHELL_JOB_TRAY_ADD:
	case SHELL_JOB_TRAY_RESTORE:
		if (ok)
		{
			g_app.tray_added = true;
			g_app.tray_retry_pending = false;
			KillTimer(g_app.hWnd, 2);
			RequestTooltip(CurrentTooltipId());
			// The hints are submitted only now, so their balloons cannot be
			// swallowed by a tray that was not there yet.
			MaybeShowSettingsReadError();
			MaybeShowFirstRunHint();
			MaybeShowTrialExpiredHint();
		}
		else
		{
			g_app.tray_added = false;
			g_app.tray_retry_pending = true;
			SetTimer(g_app.hWnd, 2, 2000, NULL);
#ifndef NDEBUG
			LOG_ERROR(&g_app.logger, "Failed to add tray icon, will retry");
#endif
		}
		break;
	case SHELL_JOB_BALLOON:
		// A swallowed balloon keeps its pending flag: the next successful tray
		// add retries it.
		if (!ok)
			break;
		if (tag == BALLOON_TAG_FIRST_RUN)
		{
			g_app.first_run_hint_pending = false;
			SaveSettings();
		}
		else if (tag == BALLOON_TAG_TRIAL_EXPIRED)
		{
			g_app.trial_expired_pending = false;
			g_app.trial_expired_notified = true;
			SaveSettings();
		}
		else if (tag == BALLOON_TAG_ABOUT_COPY)
		{
			/* Informational only: a clipboard copy has no state to persist. */
		}
		break;
	case SHELL_JOB_OPEN_URL:
		if (!ok)
			ShowErrorMessageBox(loc_str(LOC_LINK_OPEN_FAILED));
		break;
	case SHELL_JOB_TRAY_TOOLTIP:
	case SHELL_JOB_TRAY_REMOVE:
	default:
		break;
	}
}

// Tear the app down. The session-end path (WM_ENDSESSION) must not wait on
// the license thread: the session is ending and Windows kills the process as
// soon as the handler returns, so the wait would only delay the logoff. Every
// other step is shared; the guard makes the WM_ENDSESSION, WM_DESTROY and
// wWinMain error paths tear down exactly once.
static void ShutdownAppInternal(bool ending_session)
{
	if (g_app.shut_down)
		return;
	g_app.shut_down = true;

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Shutting down application...");
#endif

	// Stop the deferred-release timer, the tray retry timer, the startup
	// license timeout and the deferred review retry
	KillTimer(g_app.hWnd, 1);
	g_app.release_timer_active = false;
	KillTimer(g_app.hWnd, 2);
	KillTimer(g_app.hWnd, 3);
	KillTimer(g_app.hWnd, 4);
	g_app.review_due = false;

	// The window still exists here, so drop the session notification before
	// the hook goes. On the CreateWindowW failure path the window may already be
	// gone; unregistering it then would target a dead handle.
	if (g_app.session_notification && g_app.hWnd && IsWindow(g_app.hWnd))
	{
		WTSUnRegisterSessionNotification(g_app.hWnd);
		g_app.session_notification = false;
	}

	// Take the hook down before anything that can block. A license query still
	// inside WinRT must not keep the hook installed while the process is on its
	// way out. The tray icon is owned by the shell worker now, so it is removed
	// after the blocking steps below.
	mouse_hook_uninstall(&g_app.mouse_hook);

	// Persist the cumulative block count and any review/trial flags. The hook
	// is already gone, so no event can add to the count after this sample.
	// Only on a fully-initialized run: a failed setup must not clobber saved
	// settings.
	if (g_app.initialized)
		SaveSettings();

	// Release the popup menu, if one was built
	context_menu_destroy(&g_app.context_menu);

	// A Store query can still be inside WinRT after the window is gone. Give
	// it a short grace period only: waiting the full query budget made Exit
	// look hung. A query that misses the deadline keeps its handle and the
	// process exit reclaims it. A logoff skips the wait entirely.
	if (!ending_session && g_app.license_thread)
	{
		DWORD wait = WaitForSingleObject(g_app.license_thread, 1000);
		if (wait == WAIT_OBJECT_0)
		{
			CloseHandle(g_app.license_thread);
			g_app.license_thread = NULL;
		}
	}

	// Stop the injector before the final ups so nothing can be sent after
	// them. Every button gets an up: an extra up when the button is already
	// up produces no window message, and a held/lost state is always cleared.
	// A logoff gets a shorter wait because the process may be killed as soon
	// as WM_ENDSESSION returns.
	bool worker_stopped = debounce_stop(&g_app.debounce, ending_session ? 500 : 2000);
	if (worker_stopped)
		debounce_flush_all_ups(&g_app.debounce);

#ifndef NDEBUG
	/* The injector is stopped and the hook is gone, so this is the final count:
	   a non-zero value means the queue had to drop a release. */
	LOG_INFO(&g_app.logger, "Dropped injection batches: %I32u",
			 debounce_get_dropped_batches(&g_app.debounce));
#endif

	// Cleanup modules
	debounce_cleanup(&g_app.debounce);

	// The tray icon belongs to the shell worker: queue its removal, then stop
	// the worker, which drains the queued job before joining. The hook is
	// already gone, so this wait cannot freeze input. A worker that misses the
	// timeout keeps its resources; the process exit reclaims them.
	if (g_app.shell_worker_ready)
	{
		RequestTrayRemove();
		if (!shell_worker_stop(&g_app.shell_worker, ending_session ? 200 : 1000))
		{
#ifndef NDEBUG
			LOG_ERROR(&g_app.logger, "Shell worker did not stop in time");
#endif
		}
		g_app.shell_worker_ready = false;
	}

#ifndef NDEBUG
	logger_cleanup(&g_app.logger);
#endif

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Application shutdown complete");
#endif
}

// Normal exit path: give a still-running Store query its grace period.
static void ShutdownApp(void)
{
	ShutdownAppInternal(false);
}

// Toggle Smart Drag for one button. It is per button because the right
// button is often used for gestures, where holding the release back is
// exactly the wrong thing to do.
static void ToggleSmartDrag(MouseButton button)
{
	if (button < 0 || button >= MOUSE_BUTTON_COUNT)
		return;

	DebounceButtonConfig config = debounce_get_button_config(&g_app.debounce, button);
	debounce_set_smart_drag(&g_app.debounce, button, !config.smart_drag_enabled);
	SaveSettingsFromUi();
#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "%s Smart Drag %s", debounce_get_button_name(button),
			 !config.smart_drag_enabled ? "enabled" : "disabled");
#endif
}

static void ToggleEnableAll(void)
{
	bool is_enabled = debounce_is_any_monitored(&g_app.debounce);

	// Toggle all buttons
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
	{
		debounce_set_monitored(&g_app.debounce, i, !is_enabled);
	}

	SaveSettingsFromUi();

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "All buttons %s", !is_enabled ? "enabled" : "disabled");
#endif
}

// Toggle individual button
static void ToggleButton(MouseButton button)
{
	if (button < 0 || button >= MOUSE_BUTTON_COUNT)
		return;

	bool current_state = debounce_get_button_config(&g_app.debounce, button).monitored;
	debounce_set_monitored(&g_app.debounce, button, !current_state);

	SaveSettingsFromUi();

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "%s button %s",
			 debounce_get_button_name(button),
			 !current_state ? "enabled" : "disabled");
#endif
}

// Toggle wheel scrolling
static void ToggleWheel(void)
{
	bool current_state = debounce_get_button_config(&g_app.debounce, MOUSE_BUTTON_WHEEL).monitored;
	debounce_set_monitored(&g_app.debounce, MOUSE_BUTTON_WHEEL, !current_state);

	SaveSettingsFromUi();

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Wheel scrolling %s", !current_state ? "enabled" : "disabled");
#endif
}

// Apply preset configuration
static void ApplyPreset(const DebouncePreset *preset)
{
	if (!preset)
		return;

	debounce_apply_preset(&g_app.debounce, preset);
	SaveSettingsFromUi();

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Applied preset: L=%ums, R=%ums, M=%ums, X1=%ums, X2=%ums, W=%ums",
			 preset->left, preset->right, preset->middle, preset->x1, preset->x2, preset->wheel);
#endif
}

// Simple input box dialog state
typedef struct
{
	LPWSTR buffer;
	int buffer_size;
	int min_value;
	int max_value;
	bool ok_pressed;
	UINT dpi;
	HWND hLabel;
	HWND hEdit;
	HWND hOK;
	HWND hCancel;
	HFONT hFont;
} InputBoxState;

static void apply_input_font(InputBoxState *state)
{
	if (!state || !state->hFont)
		return;
	SendMessage(state->hLabel, WM_SETFONT, (WPARAM)state->hFont, TRUE);
	SendMessage(state->hEdit, WM_SETFONT, (WPARAM)state->hFont, TRUE);
	SendMessage(state->hOK, WM_SETFONT, (WPARAM)state->hFont, TRUE);
	SendMessage(state->hCancel, WM_SETFONT, (WPARAM)state->hFont, TRUE);
}

static void layout_input_controls(InputBoxState *state)
{
	if (!state)
		return;

	InputBoxLayout layout = ui_make_input_box_layout(state->dpi);
	SetWindowPos(state->hLabel, NULL, layout.label.left, layout.label.top,
				 layout.label.right - layout.label.left, layout.label.bottom - layout.label.top,
				 SWP_NOZORDER | SWP_NOACTIVATE);
	SetWindowPos(state->hEdit, NULL, layout.edit.left, layout.edit.top,
				 layout.edit.right - layout.edit.left, layout.edit.bottom - layout.edit.top,
				 SWP_NOZORDER | SWP_NOACTIVATE);
	SetWindowPos(state->hOK, NULL, layout.ok.left, layout.ok.top,
				 layout.ok.right - layout.ok.left, layout.ok.bottom - layout.ok.top,
				 SWP_NOZORDER | SWP_NOACTIVATE);
	SetWindowPos(state->hCancel, NULL, layout.cancel.left, layout.cancel.top,
				 layout.cancel.right - layout.cancel.left, layout.cancel.bottom - layout.cancel.top,
				 SWP_NOZORDER | SWP_NOACTIVATE);
}

// Enter and Esc in a plain child edit do not reach the parent by themselves.
static LRESULT CALLBACK InputEditProc(HWND hEdit, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR subclass_id, DWORD_PTR ref_data)
{
	(void)subclass_id;
	(void)ref_data;

	if (message == WM_KEYDOWN && wParam == VK_RETURN)
	{
		PostMessageW(GetParent(hEdit), WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
		return 0;
	}
	if (message == WM_KEYDOWN && wParam == VK_ESCAPE)
	{
		PostMessageW(GetParent(hEdit), WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
		return 0;
	}
	if (message == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE))
		return 0;

	return DefSubclassProc(hEdit, message, wParam, lParam);
}

// Input box window procedure
static LRESULT CALLBACK InputBoxProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	InputBoxState *state = (InputBoxState *)GetWindowLongPtr(hWnd, GWLP_USERDATA);

	switch (message)
	{
	case WM_COMMAND:
		if (LOWORD(wParam) == IDOK)
		{
			HWND hEdit = GetDlgItem(hWnd, 1001);
			if (hEdit && state)
			{
				GetWindowTextW(hEdit, state->buffer, state->buffer_size);
				wchar_t *end = NULL;
				long value = wcstol(state->buffer, &end, 10);
				if (end == state->buffer || *end != L'\0' ||
					value < state->min_value || value > state->max_value)
				{
					wchar_t text[INPUT_BOX_ERROR_BUFFER_SIZE];
					StringCchPrintfW(text, ARRAYSIZE(text), loc_str(LOC_INVALID_THRESHOLD),
									 state->min_value, state->max_value);
					MessageBoxW(hWnd, text, L"MouseFix", MB_OK | MB_ICONWARNING);
					SetFocus(hEdit);
					SendMessageW(hEdit, EM_SETSEL, 0, -1);
					return 0;
				}
				state->ok_pressed = true;
				DestroyWindow(hWnd);
			}
			return 0;
		}
		if (LOWORD(wParam) == IDCANCEL)
		{
			if (state)
				state->ok_pressed = false;
			DestroyWindow(hWnd);
			return 0;
		}
		break;
	case WM_DPICHANGED:
		if (state)
		{
			RECT suggested = *(RECT *)lParam;
			state->dpi = HIWORD(wParam);
			SetWindowPos(hWnd, NULL, suggested.left, suggested.top,
						 suggested.right - suggested.left,
						 suggested.bottom - suggested.top,
						 SWP_NOZORDER | SWP_NOACTIVATE);

			HFONT new_font = ui_theme_create_font(state->dpi, 12, FW_NORMAL);
			if (new_font)
			{
				HFONT old_font = state->hFont;
				state->hFont = new_font;
				apply_input_font(state);
				if (old_font)
					DeleteObject(old_font);
			}
			layout_input_controls(state);
		}
		return 0;
	case WM_CLOSE:
		DestroyWindow(hWnd);
		return 0;
	}
	return DefWindowProcW(hWnd, message, wParam, lParam);
}

// Simple input box dialog
static bool InputBox(LPCWSTR prompt, LPWSTR buffer, int buffer_size, int initial_value, int min_value, int max_value)
{
	HINSTANCE hInstance = GetModuleHandle(NULL);
	InputBoxState state = {0};
	state.buffer = buffer;
	state.buffer_size = buffer_size;
	state.min_value = min_value;
	state.max_value = max_value;
	state.dpi = 96;

	// Register a simple window class if not already registered
	WNDCLASSW wc = {0};
	wc.lpfnWndProc = InputBoxProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
	wc.lpszClassName = INPUT_BOX_CLASS_NAME;
	RegisterClassW(&wc);

	// Put the first frame on the monitor under the cursor so GetDpiForWindow
	// reports that monitor's scale.
	POINT cursor;
	GetCursorPos(&cursor);
	HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
	MONITORINFO mi;
	mi.cbSize = sizeof(mi);
	RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
	if (GetMonitorInfoW(mon, &mi))
		work = mi.rcWork;

	InputBoxLayout layout = ui_make_input_box_layout(state.dpi);
	POINT target = ui_center_in_workarea(&work,
										 layout.window.right, layout.window.bottom);
	HWND hWnd = CreateWindowExW(
		WS_EX_TOPMOST | WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW,
		INPUT_BOX_CLASS_NAME, loc_str(LOC_SET_THRESHOLD),
		WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
		target.x, target.y,
		layout.window.right, layout.window.bottom,
		NULL, NULL, hInstance, NULL);
	if (!hWnd)
		return false;

	SetWindowLongPtr(hWnd, GWLP_USERDATA, (LONG_PTR)&state);

	UINT dpi = GetDpiForWindow(hWnd);
	if (dpi == 0)
		dpi = GetDpiForSystem();
	state.dpi = dpi;
	layout = ui_make_input_box_layout(dpi);
	target = ui_center_in_workarea(&work,
								   layout.window.right, layout.window.bottom);
	SetWindowPos(hWnd, NULL, target.x, target.y,
				 layout.window.right, layout.window.bottom,
				 SWP_NOZORDER | SWP_NOACTIVATE);

	/* WM_DPICHANGED can arrive while the window is being positioned below,
	   so keep a font the handler already created instead of leaking it. */
	if (!state.hFont)
		state.hFont = ui_theme_create_font(dpi, 12, FW_NORMAL);
	state.hLabel = CreateWindowExW(0, L"STATIC", prompt,
								   WS_CHILD | WS_VISIBLE | SS_LEFT,
								   0, 0, 0, 0,
								   hWnd, (HMENU)1000, hInstance, NULL);
	state.hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
								  WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL,
								  0, 0, 0, 0,
								  hWnd, (HMENU)1001, hInstance, NULL);
	state.hOK = CreateWindowExW(0, L"BUTTON", loc_str(LOC_OK),
								WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
								0, 0, 0, 0,
								hWnd, (HMENU)IDOK, hInstance, NULL);
	state.hCancel = CreateWindowExW(0, L"BUTTON", loc_str(LOC_CANCEL),
									WS_CHILD | WS_VISIBLE,
									0, 0, 0, 0,
									hWnd, (HMENU)IDCANCEL, hInstance, NULL);

	if (!state.hLabel || !state.hEdit || !state.hOK || !state.hCancel)
	{
		if (state.hFont)
			DeleteObject(state.hFont);
		DestroyWindow(hWnd);
		return false;
	}

	layout_input_controls(&state);
	apply_input_font(&state);

	// Start from the current threshold, all selected so typing replaces it.
	wchar_t initial[16];
	StringCchPrintfW(initial, ARRAYSIZE(initial), L"%d", initial_value);
	SetWindowTextW(state.hEdit, initial);
	SendMessage(state.hEdit, EM_SETLIMITTEXT, buffer_size - 1, 0);
	SendMessage(state.hEdit, EM_SETSEL, 0, -1);
	SetWindowSubclass(state.hEdit, InputEditProc, 1, 0);
	ShowWindow(hWnd, SW_SHOW);
	SetForegroundWindow(hWnd);
	SetFocus(state.hEdit);

	// Message loop
	MSG msg;
	while (IsWindow(hWnd))
	{
		BOOL got = GetMessage(&msg, NULL, 0, 0);
		if (got == 0)
		{
			// WM_QUIT arrived while this box was open (e.g. the user picked
			// Exit from the tray). Re-post it so the outer wWinMain loop also
			// sees it and the app exits instead of hanging.
			PostQuitMessage((int)msg.wParam);
			break;
		}
		if (got == -1)
			break;

		if (!IsDialogMessage(hWnd, &msg))
		{
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
	}

	if (state.hFont)
		DeleteObject(state.hFont);

	return state.ok_pressed;
}

static void CaptureSettings(SettingsData *data)
{
	ZeroMemory(data, sizeof(*data));
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
		data->buttons[i] = debounce_get_button_config(&g_app.debounce, (MouseButton)i);
	data->cumulative_blocks = g_app.cumulative_blocks;
	data->review_prompted = g_app.review_prompted;
	data->trial_expired_notified = g_app.trial_expired_notified;
}

static void ApplySettings(const SettingsData *data)
{
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
	{
		debounce_set_threshold(&g_app.debounce, (MouseButton)i,
							   data->buttons[i].threshold_ms,
							   THRESHOLD_MIN_VALUE, THRESHOLD_MAX_VALUE);
		debounce_set_monitored(&g_app.debounce, (MouseButton)i, data->buttons[i].monitored);
		debounce_set_smart_drag(&g_app.debounce, (MouseButton)i,
								data->buttons[i].smart_drag_enabled);
	}
	g_app.cumulative_blocks = data->cumulative_blocks;
	g_app.review_prompted = data->review_prompted;
	g_app.trial_expired_notified = data->trial_expired_notified;
}

static bool SaveSettings(void)
{
	HKEY hKey;
	LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, REG_SETTINGS_KEY, 0, NULL,
								  REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hKey, NULL);
	if (opened != ERROR_SUCCESS)
	{
		SetLastError((DWORD)opened);
		return false;
	}

	SettingsData data;
	CaptureSettings(&data);
	bool saved = settings_save(hKey, &data);
	DWORD error = GetLastError();
	RegCloseKey(hKey);
	if (!saved)
		SetLastError(error);
	return saved;
}

/* A menu change that only appears to be saved is worse than a clear error.
   Background bookkeeping saves stay quiet and are retried on the next run. */
static void SaveSettingsFromUi(void)
{
	if (!SaveSettings())
	{
		DWORD error = GetLastError();
		ShowErrorMessageBox(loc_str(LOC_SETTINGS_SAVE_FAILED), error);
	}
}

static SettingsLoadStatus LoadSettingsStatus(void)
{
	HKEY hKey;
	LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, REG_SETTINGS_KEY, 0, KEY_READ, &hKey);
	if (opened == ERROR_FILE_NOT_FOUND)
		return SETTINGS_LOAD_FIRST_RUN;
	if (opened != ERROR_SUCCESS)
	{
		SetLastError((DWORD)opened);
		return SETTINGS_LOAD_ERROR;
	}

	SettingsData data;
	ZeroMemory(&data, sizeof(data));
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
		data.buttons[i] = debounce_get_button_config(&g_app.debounce, (MouseButton)i);
	data.cumulative_blocks = g_app.cumulative_blocks;
	data.review_prompted = g_app.review_prompted;
	data.trial_expired_notified = g_app.trial_expired_notified;

	bool loaded = settings_load(hKey, &data);
	ApplySettings(&data);
	RegCloseKey(hKey);
	return loaded ? SETTINGS_LOAD_OK : SETTINGS_LOAD_ERROR;
}

// Set threshold for a specific button
static void SetButtonThreshold(MouseButton button, int threshold_ms)
{
	if (button < 0 || button >= MOUSE_BUTTON_COUNT)
		return;

	debounce_set_threshold(&g_app.debounce, button, threshold_ms, THRESHOLD_MIN_VALUE, THRESHOLD_MAX_VALUE);

	SaveSettingsFromUi();

#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "%s threshold set to %dms",
			 debounce_get_button_name(button),
			 threshold_ms);
#endif
}

// Register invisible window class
static bool RegisterInvisibleClass(const HINSTANCE hInstance)
{
	WNDCLASSEX wc = {0};
	wc.cbSize = sizeof(WNDCLASSEX);
	wc.lpfnWndProc = (WNDPROC)WindowProc;
	wc.hInstance = hInstance;
	wc.lpszClassName = WINDOW_CLASS_NAME;

	return RegisterClassEx(&wc) != 0;
}

// Window procedure
static LRESULT CALLBACK WindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	switch (uMsg)
	{
	case WM_CREATE:
		g_app.hWnd = hWnd;
		if (!InitializeApp())
			return -1;

		return 0;

	case WM_TIMER:
		if (wParam == 1)
		{
			debounce_check_deferred_releases(&g_app.debounce);
			// Stop the timer once nothing is held back, so the app does not
			// keep waking every 15ms when there is no pending release.
			if (!debounce_has_pending_releases(&g_app.debounce))
			{
				KillTimer(hWnd, 1);
				g_app.release_timer_active = false;
			}
		}
		else if (wParam == 2 && g_app.tray_retry_pending)
		{
			RequestTrayAdd(false);
		}
		else if (wParam == 3 && g_app.license_watch.pending)
		{
			/* Store never answered: stop blocking the UI. The state stays
			   UNKNOWN (fail-open full); a late result may still update it.
			   This is the same pure decision the unit test pins. */
			if (store_query_watch_should_give_up(&g_app.license_watch,
												 GetTickCount64(),
												 LICENSE_STARTUP_QUERY_TIMEOUT_MS))
			{
				store_query_watch_end(&g_app.license_watch);
				KillTimer(hWnd, 3);
			}
		}
		else if (wParam == 4 && g_app.review_due)
		{
			/* The threshold only owed the prompt. Show it now if the user
			   is idle; otherwise keep polling, and stop once it was
			   attempted or can never be shown in this run. */
			MaybeShowReviewPrompt();
			if (g_app.review_prompted || g_app.review_shown_this_run ||
				(!g_app.license_watch.pending &&
				 g_app.license.state == STORE_LICENSE_EXPIRED))
			{
				KillTimer(hWnd, 4);
				g_app.review_due = false;
			}
		}
		return 0;

	case WM_NOTIFYICON:
		// NOTIFYICON_VERSION_4 puts the event in the low word and screen
		// coordinates in wParam. Left click and Enter open the menu too, so
		// the icon does something when people click it the obvious way.
		switch (LOWORD(lParam))
		{
		case WM_CONTEXTMENU:
		case NIN_SELECT:
		case NIN_KEYSELECT:
			ShowContextMenu(hWnd, GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam));
			return 0;
		}
		break;

	case WM_MOUSEFIX_SHOW:
		// A second copy was launched: point at the icon already in the tray.
		RequestBalloon(BALLOON_TAG_ALREADY_RUNNING, LOC_ALREADY_RUNNING,
					   LOC_ALREADY_RUNNING_TEXT, NIIF_INFO);
		return 0;

	case WM_MOUSEFIX_SHELL_RESULT:
		// The shell worker finished a job; only this thread may react to it.
		HandleShellResult(wParam, lParam);
		return 0;

	case WM_MOUSEFIX_LICENSE:
		{
			KillTimer(g_app.hWnd, 3);
			store_query_watch_end(&g_app.license_watch);
			g_app.license.state = (StoreLicenseState)wParam;
			g_app.license.days_remaining = (int)lParam;

			if (g_app.license_thread && WaitForSingleObject(g_app.license_thread, 0) == WAIT_OBJECT_0)
			{
				CloseHandle(g_app.license_thread);
				g_app.license_thread = NULL;
			}

			if (g_app.license.state == STORE_LICENSE_EXPIRED)
			{
				if (!g_app.trial_expired_notified)
				{
					// The tray may not be up yet when the app started at logon:
					// keep the hint pending; a successful tray add retries it.
					g_app.trial_expired_pending = true;
					MaybeShowTrialExpiredHint();
				}
			}
			else
			{
				if (g_app.license.state == STORE_LICENSE_UNKNOWN)
					OutputDebugStringW(L"MouseFix: Store license unavailable, running as full version.\n");
				// Full, trial, or unknown all keep filtering; check the review
				// trigger now that the trial state is known.
				MaybeShowReviewPrompt();
			}

			// The icon may already be in the tray with the neutral copy; the
			// license answer decides what it should read from now on.
			if (g_app.tray_added)
				RequestTooltip(CurrentTooltipId());
		}
		return 0;

	case WM_COMMAND:
		if (LOWORD(wParam) == IDM_ABOUT_DIALOG)
		{
			ShowAboutDialog();
			return 0;
		}
		if (LOWORD(wParam) == IDM_OPEN_STATS)
		{
			ShowStatsWindow();
			return 0;
		}
		if (LOWORD(wParam) == IDM_TRIAL_BUY)
		{
			OpenTrialPurchasePage();
			return 0;
		}
		if (LOWORD(wParam) == IDM_EXIT)
		{
			PostMessage(hWnd, WM_CLOSE, 0, 0);
			return 0;
		}
		if (g_app.license.state == STORE_LICENSE_EXPIRED &&
			context_menu_is_filtering_command(LOWORD(wParam)))
			return 0;                 /* the menu greys these too; belt and braces */
		if (LOWORD(wParam) == IDM_TOGGLE_ENABLE)
		{
			ToggleEnableAll();
			return 0;
		}
		if (LOWORD(wParam) >= IDM_SMART_DRAG_BASE &&
			LOWORD(wParam) < IDM_SMART_DRAG_BASE + MOUSE_BUTTON_WHEEL)
		{
			ToggleSmartDrag((MouseButton)(LOWORD(wParam) - IDM_SMART_DRAG_BASE));
			return 0;
		}
		if (LOWORD(wParam) == IDM_RESET_STATS)
		{
			/* Reset the session counters, then let an already-open statistics
			   window render the empty state in place (Spec §5 D7): the tray
			   menu can run while that window's modal loop is up. */
			StatsSnapshot snapshot;

			ResetStatistics(NULL, NULL);
			CaptureStatsSnapshot(&snapshot);
			stats_window_refresh_if_open(&snapshot);
			return 0;
		}
		if (LOWORD(wParam) == IDM_PRESET_DEFAULT)
		{
			ApplyPreset(&DEBOUNCE_PRESETS[DEBOUNCE_PRESET_DEFAULT]);
			return 0;
		}
		if (LOWORD(wParam) == IDM_PRESET_OFFICE)
		{
			ApplyPreset(&DEBOUNCE_PRESETS[DEBOUNCE_PRESET_OFFICE]);
			return 0;
		}
		if (LOWORD(wParam) == IDM_PRESET_STRICT)
		{
			ApplyPreset(&DEBOUNCE_PRESETS[DEBOUNCE_PRESET_STRICT]);
			return 0;
		}
		// Individual button toggles
		if (LOWORD(wParam) == IDM_TOGGLE_LEFT)
		{
			ToggleButton(MOUSE_BUTTON_LEFT);
			return 0;
		}
		if (LOWORD(wParam) == IDM_TOGGLE_RIGHT)
		{
			ToggleButton(MOUSE_BUTTON_RIGHT);
			return 0;
		}
		if (LOWORD(wParam) == IDM_TOGGLE_MIDDLE)
		{
			ToggleButton(MOUSE_BUTTON_MIDDLE);
			return 0;
		}
		if (LOWORD(wParam) == IDM_TOGGLE_X1)
		{
			ToggleButton(MOUSE_BUTTON_X1);
			return 0;
		}
		if (LOWORD(wParam) == IDM_TOGGLE_X2)
		{
			ToggleButton(MOUSE_BUTTON_X2);
			return 0;
		}
		if (LOWORD(wParam) == IDM_TOGGLE_WHEEL)
		{
			ToggleWheel();
			return 0;
		}

		// Quick threshold choices, laid out as base + button * stride + index.
		{
			UINT menu_id = LOWORD(wParam);
			if (menu_id >= IDM_THRESHOLD_BASE &&
				menu_id < IDM_THRESHOLD_BASE + MOUSE_BUTTON_COUNT * IDM_THRESHOLD_STRIDE)
			{
				int button_id = (int)(menu_id - IDM_THRESHOLD_BASE) / IDM_THRESHOLD_STRIDE;
				int threshold_index = (int)(menu_id - IDM_THRESHOLD_BASE) % IDM_THRESHOLD_STRIDE;

				if (threshold_index < BUTTON_THRESHOLD_COUNT)
				{
					SetButtonThreshold((MouseButton)button_id,
						context_menu_threshold_value((MouseButton)button_id, threshold_index));
					return 0;
				}
			}
		}

		// Custom threshold input
		{
			UINT menu_id = LOWORD(wParam);
			if (menu_id >= IDM_THRESHOLD_CUSTOM_BASE &&
				menu_id < IDM_THRESHOLD_CUSTOM_BASE + MOUSE_BUTTON_COUNT)
			{
				int button_id = (int)(menu_id - IDM_THRESHOLD_CUSTOM_BASE);
				wchar_t input[INPUT_BOX_INPUT_BUFFER_SIZE] = L"";
				wchar_t prompt[INPUT_BOX_PROMPT_BUFFER_SIZE];
				StringCchPrintf(prompt, INPUT_BOX_PROMPT_BUFFER_SIZE, loc_str(LOC_ENTER_THRESHOLD_FMT),
								loc_button_name(button_id), THRESHOLD_MIN_VALUE, THRESHOLD_MAX_VALUE);

				DebounceButtonConfig config = debounce_get_button_config(&g_app.debounce, (MouseButton)button_id);
				/* The input box is modal too, so a deferred prompt stays
				   deferred until it closes. */
				g_app.modal_depth++;
				bool entered = InputBox(prompt, input, _countof(input),
						 (int)config.threshold_ms,
						 THRESHOLD_MIN_VALUE, THRESHOLD_MAX_VALUE);
				g_app.modal_depth--;
				/* The session can end inside the input box's message pump:
				   teardown has already deleted the debouncer's locks, so the
				   continuation must not write the threshold. */
				if (g_app.shut_down)
					return 0;
				if (entered)
				{
					SetButtonThreshold((MouseButton)button_id, _wtoi(input));
				}
				return 0;
			}
		}
		break;

	case WM_QUERYENDSESSION:
		// Let the logoff or shutdown proceed; WM_ENDSESSION does the cleanup.
		return TRUE;

	case WM_ENDSESSION:
		// wParam TRUE means the session is really ending: this is the last
		// chance to release a held button, and there is no time to wait on the
		// license thread or a stuck injector.
		if (wParam)
		{
			ShutdownAppInternal(true);
			// Tear the window down too: the license thread is deliberately not
			// joined, and its post must never reach a handler that touches the
			// critical sections already deleted above. WM_DESTROY is a no-op
			// via the shut_down guard and posts WM_QUIT, ending wWinMain's loop.
			DestroyWindow(hWnd);
		}
		return 0;

	case WM_WTSSESSION_CHANGE:
		// The release can land on the secure desktop while the session is
		// locked, so the hook never sees it. Recover when the desktop returns.
		// A recovery batch the inject queue refused is retried by the timer.
		if (wParam == WTS_SESSION_UNLOCK)
		{
			if (!debounce_recover_from_lost_input(&g_app.debounce))
				ArmReleaseTimer();
		}
		return 0;

	case WM_POWERBROADCAST:
		// Same for a release lost across a suspend/resume. Every other
		// power event, suspend queries included, still goes to DefWindowProc
		// so answering them keeps its original meaning.
		if (wParam == PBT_APMRESUMEAUTOMATIC)
		{
			if (!debounce_recover_from_lost_input(&g_app.debounce))
				ArmReleaseTimer();
			return TRUE;
		}
		break;

	case WM_CLOSE:
		DestroyWindow(hWnd);
		break;

	case WM_DESTROY:
		ShutdownApp();
		if (g_app.initialized)
			PostQuitMessage(0);
		return 0;

	default:
		if (uMsg == g_app.taskbar_created_msg)
		{
			// Explorer restarted and dropped every icon: add it back. The
			// tooltip and hints follow only after the worker confirms the add.
			g_app.tray_added = false;
			RequestTrayAdd(true);
		}
		break;
	}

	return DefWindowProc(hWnd, uMsg, wParam, lParam);
}

// Show context menu
static void ShowContextMenu(const HWND hWnd, const int x, const int y)
{
	/* The Store license is read once at startup (see RequestLicenseQuery at init).
	   Do not re-query here: a per-open Store call was the 0xC0000005 crash path. */
	SetForegroundWindow(hWnd);
	/* The menu is a modal surface: the review prompt must wait for it. */
	g_app.modal_depth++;
	context_menu_show(&g_app.context_menu, hWnd, x, y, &g_app.debounce, &g_app.license,
					  g_app.cumulative_blocks);
	g_app.modal_depth--;
}

/* The About window's diagnostics text is fixed English support copy (Spec §7),
   so every value below deliberately bypasses loc_str: the UI strings stay
   localizable, the pasted support text does not. */
typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);

static const wchar_t *DiagnosticsArchitecture(void)
{
#if defined(_M_ARM64)
	return L"ARM64";
#elif defined(_M_IX86)
	return L"x86";
#else
	return L"x64";
#endif
}

/* "10.0.22631": GetVersionEx would lie behind the compatibility shims, so read
   the real build through RtlGetVersion. It is resolved dynamically so the
   product keeps its existing import libraries. */
static void DiagnosticsWindowsVersion(wchar_t *out, size_t cap)
{
	FARPROC proc = NULL;
	RtlGetVersionFn rtl_get_version = NULL;
	OSVERSIONINFOW info;
	HMODULE ntdll;

	if (!out || cap == 0)
		return;
	out[0] = L'\0';

	ntdll = GetModuleHandleW(L"ntdll.dll");
	if (ntdll)
		proc = GetProcAddress(ntdll, "RtlGetVersion");
	/* Copy the function pointer instead of casting it, which would trip the
	   unsafe-conversion warning at /W4. */
	CopyMemory(&rtl_get_version, &proc, sizeof(rtl_get_version));

	ZeroMemory(&info, sizeof(info));
	info.dwOSVersionInfoSize = sizeof(info);
	if (rtl_get_version && rtl_get_version(&info) == 0 &&
		SUCCEEDED(StringCchPrintfW(out, cap, L"%lu.%lu.%lu", info.dwMajorVersion,
								   info.dwMinorVersion, info.dwBuildNumber)))
		return;
	StringCchCopyW(out, cap, L"unknown");
}

/* Fixed English preset names from Spec §7; the menu labels stay localized. */
static const wchar_t *DiagnosticsPresetName(void)
{
	if (debounce_matches_preset(&g_app.debounce, &DEBOUNCE_PRESETS[DEBOUNCE_PRESET_DEFAULT]))
		return L"Default (50ms)";
	if (debounce_matches_preset(&g_app.debounce, &DEBOUNCE_PRESETS[DEBOUNCE_PRESET_OFFICE]))
		return L"Office (60ms)";
	if (debounce_matches_preset(&g_app.debounce, &DEBOUNCE_PRESETS[DEBOUNCE_PRESET_STRICT]))
		return L"Strict (40ms)";
	return L"Custom";
}

/* APP_VERSION_STRING is an ANSI literal (the .rc uses it too); the UI
   diagnostics and version line need the same numbers as wide text. */
static void FormatAppVersion(wchar_t *out, size_t cap)
{
	if (!out || cap == 0)
		return;
	StringCchPrintfW(out, cap, L"%d.%d.%d", APP_VERSION_MAJOR, APP_VERSION_MINOR,
					 APP_VERSION_PATCH);
}

static void DiagnosticsLicenseName(wchar_t *out, size_t cap)
{
	if (!out || cap == 0)
		return;
	out[0] = L'\0';

	switch (g_app.license.state)
	{
	case STORE_LICENSE_FULL:
		StringCchCopyW(out, cap, L"Full");
		break;
	case STORE_LICENSE_TRIAL:
		if (g_app.license.days_remaining == 1)
			StringCchPrintfW(out, cap, L"Trial (1 day left)");
		else
			StringCchPrintfW(out, cap, L"Trial (%d days left)", g_app.license.days_remaining);
		break;
	case STORE_LICENSE_EXPIRED:
		StringCchCopyW(out, cap, L"Expired");
		break;
	case STORE_LICENSE_UNKNOWN:
	default:
		StringCchCopyW(out, cap, L"Unknown");
		break;
	}
}

/* Assemble the Spec §7 support text and copy it. The balloon reports the
   outcome; a failed format is treated as a failed copy. */
static void CopyDiagnosticsText(void)
{
	UiDiagnostics diag;
	wchar_t version[16];
	wchar_t windows_version[32];
	wchar_t license[64];
	wchar_t text[1024];
	bool copied;

	ZeroMemory(&diag, sizeof(diag));
	FormatAppVersion(version, ARRAYSIZE(version));
	DiagnosticsWindowsVersion(windows_version, ARRAYSIZE(windows_version));
	DiagnosticsLicenseName(license, ARRAYSIZE(license));

	diag.version = version;
	diag.channel = store_license_has_package_identity() ? L"Microsoft Store" : L"Portable";
	diag.arch = DiagnosticsArchitecture();
	diag.windows_version = windows_version;
	diag.preset = DiagnosticsPresetName();
	diag.license = license;
	/* Expired pauses filtering even when the buttons still look enabled. */
	diag.filtering_enabled = context_menu_filtering_available(g_app.license.state) &&
							 debounce_is_any_monitored(&g_app.debounce);
	diag.session_total = debounce_get_total_blocks(&g_app.debounce);
	diag.cumulative_total = g_app.cumulative_blocks;
	for (int i = 0; i < DEBOUNCE_BLOCK_TYPE_COUNT; i++)
		diag.type_counts[i] = debounce_get_type_blocks(&g_app.debounce, (DebounceBlockType)i);
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
		diag.button_counts[i] = debounce_get_button_blocks(&g_app.debounce, (MouseButton)i);

	copied = ui_format_diagnostics(text, ARRAYSIZE(text), &diag) && ui_theme_copy_text(text);
	if (copied)
		RequestBalloon(BALLOON_TAG_ABOUT_COPY, LOC_ABOUT_WINDOW_TITLE, LOC_ABOUT_COPY_DONE, NIIF_INFO);
	else
		RequestBalloon(BALLOON_TAG_ABOUT_COPY, LOC_ABOUT_WINDOW_TITLE, LOC_ABOUT_COPY_FAILED, NIIF_WARNING);
}

/* Assemble the snapshot the statistics window renders. Everything it shows
   comes from here, so the menu entry and the window cannot disagree. */
static void CaptureStatsSnapshot(StatsSnapshot *out)
{
	if (!out)
		return;
	ZeroMemory(out, sizeof(*out));
	out->session_total = debounce_get_total_blocks(&g_app.debounce);
	out->cumulative_total = g_app.cumulative_blocks;
	for (int i = 0; i < DEBOUNCE_BLOCK_TYPE_COUNT; i++)
		out->type_counts[i] = debounce_get_type_blocks(&g_app.debounce, (DebounceBlockType)i);
	for (int i = 0; i < MOUSE_BUTTON_COUNT; i++)
		out->button_counts[i] = debounce_get_button_blocks(&g_app.debounce, (MouseButton)i);
	/* Expired pauses filtering even when the buttons still look enabled. */
	out->filtering_enabled = context_menu_filtering_available(g_app.license.state) &&
							 debounce_is_any_monitored(&g_app.debounce);
}

/* The one reset path, shared by the tray menu item and the statistics window's
   reset button. Only the session counters restart at zero; the persisted
   cumulative total (and the review trigger that reads it) is untouched. */
static bool ResetStatistics(void *ctx, StatsSnapshot *next)
{
	(void)ctx;
	debounce_reset_statistics(&g_app.debounce);
	/* Drop the sampling baseline too, or the first blocks after a reset are
	   lost from the cumulative total. */
	g_app.last_seen_blocks = 0;
#ifndef NDEBUG
	LOG_INFO(&g_app.logger, "Statistics reset");
#endif
	if (next)
		CaptureStatsSnapshot(next);
	return true;
}

/* Open the statistics window. A second command while the local modal loop runs
   brings the open window forward instead of opening a duplicate. */
static void ShowStatsWindow(void)
{
	StatsSnapshot snapshot;

	if (g_app.modal_depth > 0)
	{
		stats_window_focus_existing();
		return;
	}

	CaptureStatsSnapshot(&snapshot);
	g_app.modal_depth++;
	if (!stats_window_show(g_app.hWnd, &snapshot, ResetStatistics, NULL))
		LOG_ERROR(&g_app.logger, "Failed to open the statistics window");
	g_app.modal_depth--;
}

/* Open the About window and run the action it returns. A second command while
   the local modal loop runs brings the open window forward instead of opening
   a duplicate. */
static void ShowAboutDialog(void)
{
	wchar_t version[16];
	wchar_t version_line[128];
	wchar_t trial_line[128];
	const wchar_t *channel;
	const wchar_t *trial = NULL;
	AboutWindowInfo info;
	AboutAction action;

	if (g_app.modal_depth > 0)
	{
		about_window_focus_existing();
		return;
	}

	version_line[0] = L'\0';
	trial_line[0] = L'\0';
	channel = store_license_has_package_identity() ? loc_str(LOC_ABOUT_CHANNEL_STORE)
												  : loc_str(LOC_ABOUT_CHANNEL_PORTABLE);
	FormatAppVersion(version, ARRAYSIZE(version));
	ui_format_version_line(version_line, ARRAYSIZE(version_line),
						   loc_str(LOC_ABOUT_VERSION_FMT), version, channel);

	/* TRIAL reuses the plural-aware formatter; EXPIRED has its own menu string. */
	if (g_app.license.state == STORE_LICENSE_TRIAL)
	{
		if (loc_format_trial_text(trial_line, ARRAYSIZE(trial_line), g_app.license.days_remaining))
			trial = trial_line;
	}
	else if (g_app.license.state == STORE_LICENSE_EXPIRED)
	{
		if (SUCCEEDED(StringCchCopyW(trial_line, ARRAYSIZE(trial_line),
								 loc_str(LOC_TRIAL_EXPIRED_MENU))))
			trial = trial_line;
	}

	info.version_line = version_line;
	info.trial_line = trial;
	/* D5: the store entry point only appears for the trial/expired states. */
	info.show_store = (g_app.license.state == STORE_LICENSE_TRIAL ||
					   g_app.license.state == STORE_LICENSE_EXPIRED);

	g_app.modal_depth++;
	action = about_window_show(g_app.hWnd, &info);
	g_app.modal_depth--;

	/* WM_ENDSESSION can tear the app down inside the window's modal loop. */
	if (g_app.shut_down)
		return;

	switch (action)
	{
	case ABOUT_ACTION_COPY_DIAGNOSTICS:
		CopyDiagnosticsText();
		break;
	case ABOUT_ACTION_EMAIL_FEEDBACK:
	{
		wchar_t url[128];
		if (ui_format_support_mail_url(url, ARRAYSIZE(url), version))
			RequestOpenUrl(url);
		else
			ShowErrorMessageBox(loc_str(LOC_LINK_OPEN_FAILED));
		break;
	}
	case ABOUT_ACTION_OPEN_STORE:
		RequestOpenUrl(STORE_PAGE_URL);
		break;
	case ABOUT_ACTION_NONE:
	default:
		break;
	}
}

// Read the license outside the UI thread, once at startup. A Store call that
// never answers gives up after LICENSE_STARTUP_QUERY_TIMEOUT_MS so it cannot
// block the review prompt forever.
static void RequestLicenseQuery(void)
{
	if (g_app.license_watch.pending)
		return;

	store_query_watch_begin(&g_app.license_watch, GetTickCount64());
	SetTimer(g_app.hWnd, 3, LICENSE_STARTUP_QUERY_TIMEOUT_MS, NULL);

	HANDLE worker = CreateThread(NULL, 0, LicenseQueryThread, NULL, 0, NULL);
	if (worker)
	{
		g_app.license_thread = worker;
		return;
	}

	// A failed query is the existing fail-open path: keep filtering.
	store_query_watch_end(&g_app.license_watch);
	g_app.license.state = STORE_LICENSE_UNKNOWN;
	g_app.license.days_remaining = 0;
	PostMessage(g_app.hWnd, WM_MOUSEFIX_LICENSE,
				(WPARAM)g_app.license.state, (LPARAM)g_app.license.days_remaining);
}

// Open the trial-purchase page (used when the trial has ended or is running).
static void OpenTrialPurchasePage(void)
{
	RequestOpenUrl(TRIAL_PURCHASE_URL);
}

// Open the Store review page directly. The native review API has a known
// access-violation path and adds nothing here.
static void OpenReviewPage(void)
{
	RequestOpenUrl(REVIEW_URL);
}

// Worker thread: read the Store license, then hand the result back to the
// UI thread. The read may touch the network, so it never runs on the UI thread.
static DWORD WINAPI LicenseQueryThread(LPVOID param)
{
	(void)param;
	StoreLicenseInfo info;
	store_license_query(&info);
	PostMessage(g_app.hWnd, WM_MOUSEFIX_LICENSE, (WPARAM)info.state, (LPARAM)info.days_remaining);
	return 0;
}

// A native dialog with two buttons: "rate now" and "later". Returns false if
// the dialog could not be shown, so the caller can bail without persisting.
static bool ShowReviewPrompt(void)
{
	TASKDIALOG_BUTTON buttons[2] = {
		{ 1, loc_str(LOC_REVIEW_RATE) },
		{ 2, loc_str(LOC_REVIEW_LATER) },
	};

	TASKDIALOGCONFIG cfg = {0};
	cfg.cbSize = sizeof(cfg);
	cfg.hwndParent = g_app.hWnd;
	cfg.pszWindowTitle = L"MouseFix";
	cfg.pszMainInstruction = loc_str(LOC_REVIEW_TITLE);
	cfg.pszContent = loc_str(LOC_REVIEW_TEXT);
	cfg.cButtons = 2;
	cfg.pButtons = buttons;
	cfg.nDefaultButton = review_prompt_default_button();
	if (review_prompt_allows_escape())
		cfg.dwFlags |= TDF_ALLOW_DIALOG_CANCELLATION;

	int result = 0;
	/* The task dialog is a modal surface: the deferred retry must see it. */
	g_app.modal_depth++;
	HRESULT hr = TaskDialogIndirect(&cfg, &result, NULL, NULL);
	g_app.modal_depth--;
	if (SUCCEEDED(hr) && result == 1)
		OpenReviewPage();

	/* A dialog that could not be shown must not burn the prompt. */
	return SUCCEEDED(hr);
}

// Show the review prompt once the trigger holds, and remember that it was
// shown. Never collides with the trial-ended prompt (that one wins).
static void MaybeShowReviewPrompt(void)
{
	if (g_app.shut_down)
		return;

	ReviewDecisionInput in = {0};
	in.cumulative_blocks = g_app.cumulative_blocks;
	in.already_prompted = g_app.review_prompted;
	in.license_pending = g_app.license_watch.pending;
	in.expired = g_app.license.state == STORE_LICENSE_EXPIRED;
	in.any_button_down = debounce_any_button_active(&g_app.debounce);
	in.any_pending_release = debounce_has_pending_releases(&g_app.debounce);
	in.modal_open = g_app.modal_depth > 0;

	/* Deferred, not dropped: while the user is busy the retry timer keeps
	   asking, so the one prompt is spent on an idle moment. */
	if (!review_gate_can_show(&in))
		return;
	if (!review_gate_should_attempt(g_app.review_prompted,
									g_app.review_shown_this_run, &in))
		return;

	g_app.review_shown_this_run = true; /* one attempt per run */
	bool shown = ShowReviewPrompt();
	/* WM_ENDSESSION can tear the app down inside the modal dialog's message
	   pump. The debouncer's critical sections are gone by the time the call
	   returns, so the continuation must not persist anything. */
	if (g_app.shut_down)
		return;
	if (shown)
	{
		g_app.review_prompted = true;
		SaveSettings();
	}
}

// Fold each newly blocked event into the persisted cumulative count. A "Reset
// Statistics" zeroes the debouncer's own counters but not this one, so the
// review trigger keeps its history.
static void AccumulateCumulativeBlocks(void)
{
	uint32_t total = debounce_get_total_blocks(&g_app.debounce);
	g_app.cumulative_blocks = cumulative_blocks_next(g_app.cumulative_blocks,
													 g_app.last_seen_blocks,
													 total);
	g_app.last_seen_blocks = total;

	/* The threshold only makes the prompt owed. It is shown later, from the
	   retry timer, once the user is idle; never from this hook callback. */
	if (!g_app.review_prompted && !g_app.review_shown_this_run &&
		!g_app.review_due &&
		g_app.cumulative_blocks >= REVIEW_BLOCK_THRESHOLD)
	{
		g_app.review_due = true;
		if (!SetTimer(g_app.hWnd, 4, 1000, NULL))
			g_app.review_due = false;
	}
}

// Show error message box
static void CDECL ShowErrorMessageBox(LPCWSTR message, ...)
{
	WCHAR buffer[INPUT_BOX_ERROR_BUFFER_SIZE];
	va_list args;
	va_start(args, message);
	StringCchVPrintf(buffer, ARRAYSIZE(buffer), message, args);
	va_end(args);

	/* The message box is modal: a deferred review prompt waits for it. */
	g_app.modal_depth++;
	MessageBox(NULL, buffer, L"MouseFix", MB_OK | MB_ICONERROR);
	g_app.modal_depth--;
}

// A second launch must hand the request to the copy that already runs instead
// of vanishing silently. That copy owns the mutex before it registers the
// window class, so the first lookup can miss it.
//
// The old process keeps the mutex until the very end of wWinMain even though it
// destroys its window earlier (Exit can block on the license thread and the
// injector). A launch that races that window retries the mutex itself, not just
// the window: if the old process ended first, this function takes over its role
// and the caller starts normally instead of reporting success and exiting. The
// stale handle from the first CreateMutexW has to be closed before each retry,
// or it would keep the named mutex alive and ERROR_ALREADY_EXISTS forever.
static InstanceResult ActivateExistingInstance(void)
{
	if (g_app.mutex)
	{
		CloseHandle(g_app.mutex);
		g_app.mutex = NULL;
	}

	for (int attempt = 0; attempt < INSTANCE_RETRY_ATTEMPTS; attempt++)
	{
		Sleep(INSTANCE_RETRY_DELAY_MS);

		// A live window wins: the old copy is neither between CreateWindow and
		// its message loop nor past DestroyWindow, so the balloon reaches it.
		HWND existing = FindWindowW(WINDOW_CLASS_NAME, NULL);
		if (existing)
		{
			/* UIPI fails the post with ERROR_ACCESS_DENIED when the running
			   copy sits at a higher integrity level (elevated); say why the
			   launch cannot hand off. Other failures are transient (the old
			   window can die right after FindWindow), so keep retrying. */
			SetLastError(0);
			if (!PostMessageW(existing, WM_MOUSEFIX_SHOW, 0, 0))
			{
				if (GetLastError() == ERROR_ACCESS_DENIED)
				{
					ShowErrorMessageBox(loc_str(LOC_ALREADY_RUNNING_ELEVATED));
					return INSTANCE_REPORTED;
				}
				continue; // transient: keep retrying the hand-off
			}
			/* The post can also succeed into a window that is not pumping:
			   during a slow shutdown the old copy's thread is blocked inside
			   WM_DESTROY (license wait, injector stop, shell worker join), so
			   the queued WM_MOUSEFIX_SHOW is thrown away and the new launch
			   would exit as if the hand-off worked. Probe with a short
			   synchronous message; a window that does not answer in time is
			   exiting or hung, so keep retrying and end with the
			   LOC_ALREADY_EXITING box on exhaustion. */
			DWORD_PTR probe = 0;
			if (!SendMessageTimeoutW(existing, WM_NULL, 0, 0,
									 SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &probe))
				continue; // still shutting down: keep retrying the hand-off
			return INSTANCE_ACTIVATED;
		}

		SetLastError(0);
		HANDLE mutex = CreateMutexW(NULL, TRUE, MUTEX_GUID);
		DWORD error = GetLastError();
		if (mutex && error != ERROR_ALREADY_EXISTS)
		{
			g_app.mutex = mutex;
			return INSTANCE_ACQUIRED;
		}
		if (mutex)
			CloseHandle(mutex);
		else if (error != ERROR_ACCESS_DENIED)
			return INSTANCE_FAILED;
	}

	/* The budget ran out while the old copy still holds the mutex: it is
	   stuck shutting down. Do not exit as if the hand-off worked. */
	ShowErrorMessageBox(loc_str(LOC_ALREADY_EXITING));
	return INSTANCE_REPORTED;
}

// Entry point
int CALLBACK wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ PWSTR lpCmdLine, _In_ int nCmdShow)
{
	(void)hPrevInstance;
	/* The entry point must keep all four parameters (stdcall ABI on x86), so
	   mark the unused command line argument here instead of leaving C4100,
	   which is fatal under /W4 /WX. */
	(void)lpCmdLine;
	(void)nCmdShow;

	// Keep the tray menu and the threshold dialog sharp on scaled displays.
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	// Limit to one instance. An existing mutex, or one that a copy at another
	// integrity level owns, means another copy is already running: hand the
	// launch to it instead of starting a second hook.
	SetLastError(0);
	g_app.mutex = CreateMutexW(NULL, TRUE, MUTEX_GUID);
	DWORD mutex_error = GetLastError();

	if (mutex_error == ERROR_ALREADY_EXISTS || mutex_error == ERROR_ACCESS_DENIED)
	{
		InstanceResult instance = ActivateExistingInstance();
		if (instance == INSTANCE_FAILED)
		{
			DWORD instance_error = GetLastError();
			ShowErrorMessageBox(loc_str(LOC_ERR_MUTEX), instance_error);
			return EXIT_FAILURE;
		}
		if (instance == INSTANCE_ACTIVATED)
			return EXIT_SUCCESS;

		// INSTANCE_REPORTED: the specific cause is already on screen, so
		// only the exit code is left to report.
		if (instance == INSTANCE_REPORTED)
			return EXIT_FAILURE;

		// INSTANCE_ACQUIRED: the old copy ended while we retried, so the
		// mutex is ours now. Fall through and start normally instead of
		// silently doing nothing.
	}

	if (!g_app.mutex)
	{
		ShowErrorMessageBox(loc_str(LOC_ERR_MUTEX), mutex_error);
		return EXIT_FAILURE;
	}

	g_app.hInstance = hInstance;
	g_app.init_error = LOC_COUNT;

	// Register window class
	if (!RegisterInvisibleClass(hInstance))
	{
		ShowErrorMessageBox(loc_str(LOC_ERR_CLASS), GetLastError());
		ReleaseMutex(g_app.mutex);
		CloseHandle(g_app.mutex);
		return EXIT_FAILURE;
	}

	// Create window. InitializeApp runs from WM_CREATE, so a failure there
	// leaves the first real cause behind.
	if (!CreateWindowW(WINDOW_CLASS_NAME, L"MouseFix", 0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL))
	{
		LocId error = g_app.init_error != LOC_COUNT ? g_app.init_error : LOC_ERR_WINDOW;
		DWORD error_code = g_app.init_error != LOC_COUNT ? g_app.init_error_code : GetLastError();
		// InitializeApp may have run partially (the shell worker is started
		// before the hook): tear down whatever it started before the error box
		// runs its own message pump. The shut_down guard keeps this idempotent
		// if WM_DESTROY already ran during the failed CreateWindowW.
		ShutdownAppInternal(false);
		ShowErrorMessageBox(loc_str(error), error_code);
		ReleaseMutex(g_app.mutex);
		CloseHandle(g_app.mutex);
		return EXIT_FAILURE;
	}

	// Message loop
	MSG msg;
	BOOL ret;
	while ((ret = GetMessage(&msg, NULL, 0, 0)) != 0)
	{
		if (ret != -1)
		{
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
		else
		{
			DWORD error = GetLastError();
			ShowErrorMessageBox(loc_str(LOC_ERR_UNEXPECTED), error);
			ShutdownApp();
			ReleaseMutex(g_app.mutex);
			CloseHandle(g_app.mutex);
			return (int)error;
		}
	}

	// Cleanup
	UnregisterClass(WINDOW_CLASS_NAME, hInstance);
	UnregisterClass(INPUT_BOX_CLASS_NAME, hInstance);
	ReleaseMutex(g_app.mutex);
	CloseHandle(g_app.mutex);

	return (int)msg.wParam;
}