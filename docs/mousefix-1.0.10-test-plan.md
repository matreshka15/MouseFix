# MouseFix 1.0.10 test plan

Date: 2026-11-26
Baseline: 1.0.9, commit `4fe20f0`, branch `release/1.0.10` (local only).

## What this release changes

| Area | Change | Covered by |
| --- | --- | --- |
| Replay race | A physical up that arrives while the replayed up+down batch is in flight is held until the batch is sent (or 1s stall timeout) | Unit tests, `replay_harness race` |
| Review prompt | A dialog that cannot be shown no longer counts as "already asked"; one attempt per run | Unit tests |
| Clock | A system clock that moves backwards does not trigger the 7-day review prompt | Unit tests |
| Inject queue | Whole-batch enqueue or whole-batch drop; overflow counted in `droppedBatches` | Unit tests |
| Shutdown | The injector is stopped, then every mouse button gets one up | Unit tests |
| Input box | Centered in the work area of the monitor under the cursor | Unit tests |
| Migration comment | Corrected to match the 1.0.8 global switch | — |
| Issue #4 | Experiment only; no product change (see below) | `fg_harness` + `gesture_mimic` |

## Layers and what they can prove

| Layer | Tool | Proves | Cannot prove |
| --- | --- | --- | --- |
| Unit | `test_smart_drag_new.exe` (real state machine, stubbed `SendInput`) | State transitions, replay ordering, gating, overflow, review/clock logic, geometry | Real hook, real injection, foreground rules |
| Replay | `replay_harness.exe` (real `WH_MOUSE_LL`, real injection thread, real target window) | Event order in the real input queue, slow-injection stuck button, gated release | Electrical chatter, real gesture tools |
| Foreground | `fg_harness.exe` + `gesture_mimic.exe` | Whether the "swallowed up, injected later" topology changes `SetForegroundWindow` behavior | Real MouseInc internals; synthetic vs. physical input differences |
| Build | msbuild, makeappx | Version resource, package identity, architecture, unpack | Store signing/review |
| Smoke | real exe | Startup, single instance, WM_CLOSE exit | Full tray interaction |

## Issue #4 experiment result

Rig: `gesture_mimic.exe` starts first with a passive hook; `fg_harness.exe` starts
second, so its hook sees events first and runs the real `DebounceManager` for the
right button. The harness drives a 350ms right-button hold with `SendInput`; in
`on` mode it swallows the physical up and injects one 150ms later. The mimic
launches Notepad4 on the up and calls `SetForegroundWindow`.

Matrix (4 modes × 3 runs, Windows 11 Home China 10.0.26200):

| Mode | foreground_ok | Expected |
| --- | --- | --- |
| off (control) | 1, 1, 1 | 1 (3/3) |
| on (reproduction) | 1, 1, 1 | 0 (3/3) |
| afw-before | 1, 1, 1 | 1 |
| afw-after | 1, 1, 1 | 1 |

The reproduction group did not fail, so the synthetic topology does not
reproduce the foreground refusal from issue #4. Per the pre-declared rule, the
experiment is invalid and no `AllowSetForegroundWindow` call was added to the
product. The 1.0.9 mitigation stays: Smart Drag defaults to the left button only,
and both READMEs now tell gesture-tool users to turn it off for the button their
tool consumes.

Raw data: `mousefix-store/1.0.10/evidence/fg_matrix.csv`,
`fg_harness.log`, `mimic.csv`.

## Reproduction commands

```bat
cd /d C:\Users\Admin\Desktop\ideas\MouseFix_Clean
call build_test.bat
MouseFix\tests\test_smart_drag_new.exe

cd /d C:\Users\Admin\Desktop\Assistant\hermes\mousefix-store\_test
call build_replay_harness.bat
replay_harness.exe basic
replay_harness.exe race

call build_gesture_mimic.bat
call build_fg_harness.bat
powershell -ExecutionPolicy Bypass -File run_fg_matrix.ps1
```

The desktop harnesses move the cursor, swallow test clicks on a small topmost
window, and (for the #4 matrix) open and terminate Notepad4. They save and
restore the cursor, unhook before the final up, and carry an 8–12s watchdog.

## Not verified

- Real worn-out mouse chatter distribution.
- Real MouseInc behavior on a physical device.
- Precision touchpad device identification (issue #10).
- Wheel direction semantics (issue #2).
- Automatic threshold learning (issue #1).
- Elevated foreground windows rejecting injected input (UIPI).
- Store license, trial and review prompts at runtime.
- ARM64 runtime behavior.
