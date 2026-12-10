#pragma once

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include "time_manager.h"

/* THREAD INVARIANT: the thread that installs this hook (the UI thread) must
   never block. A low-level hook is synchronous: the system waits for this
   thread to dispatch the callback. A long Shell/COM wait here freezes global
   mouse input and, past LowLevelHooksTimeout, makes Windows silently remove
   the hook. Tray and Shell calls belong to shell_worker. */

/* Marks input MouseFix injected itself. The driver's synthetic input and
   MouseFix's replay both arrive as LLMHF_INJECTED, so the tests need a tag
   to tell a replay from the harness driving the state machine. */
#define MOUSEFIX_INJECT_MAGIC ((ULONG_PTR)0x4D465849)

// Mouse button types
typedef enum
{
	MOUSE_BUTTON_UNKNOWN = -1,
	MOUSE_BUTTON_LEFT,
	MOUSE_BUTTON_RIGHT,
	MOUSE_BUTTON_MIDDLE,
	MOUSE_BUTTON_X1,
	MOUSE_BUTTON_X2,
	MOUSE_BUTTON_WHEEL,
	MOUSE_BUTTON_COUNT
} MouseButton;

// Mouse event structure
typedef struct
{
	MouseButton button;
	uint64_t timestamp;
	bool is_down;
	long x;
	long y;
	bool is_injected;
	int32_t data;
	uintptr_t extra_info;
} MouseEvent;

// Mouse hook callback function type
typedef LRESULT(CALLBACK *MouseHookCallback)(const MouseEvent *event, void *user_data);

// Mouse hook manager
typedef struct
{
	HHOOK hook;
	MouseHookCallback callback;
	void *user_data;
	const TimeManager *time_manager;
	bool installed;
} MouseHookManager;

// Initialize mouse hook manager
bool mouse_hook_init(MouseHookManager *manager, MouseHookCallback callback, void *user_data);

// Install mouse hook
bool mouse_hook_install(MouseHookManager *manager);

// Uninstall mouse hook
void mouse_hook_uninstall(MouseHookManager *manager);

// Get button from WPARAM and MSLLHOOKSTRUCT
MouseButton mouse_hook_get_button(WPARAM wParam, PMSLLHOOKSTRUCT pdata);

// Check if button is pressed
bool mouse_hook_is_button_down(WPARAM wParam);