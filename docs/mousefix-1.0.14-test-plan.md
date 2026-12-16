# MouseFix 1.0.14 Test Plan

Source builds only. The Store package must be verified separately on a machine
with package identity; the source exe short-circuits to UNKNOWN.

The 1.0.14 release renames no concepts and moves no thresholds. What changed is
where Shell calls run, how the trial-end state is presented, a set of input
edge cases, and how a release is packaged and evidenced. The gates below verify
those changes plus the unchanged filtering behaviour.

## 1. Unit tests

```powershell
MouseFix\tests\run_tests.ps1
```

The script builds the suite (`build_test.bat`, `/W4 /WX`) and then runs
`test_smart_drag_new.exe`. Expected in a normal Windows account:

```
Result: 606/606 checks passed in 108 tests (skips=0)
test-gate: PASS
```

exit code 0.

Restricted environments (sandboxed CI, locked-down kiosk) that cannot write
`HKCU` skip the 6 registry fixtures instead of failing. There the script accepts
`Result: 582/582 checks passed in 108 tests (skips=6)` with exactly 6
`SKIP: ... (access denied)` lines and exit code 0. The 582 is 606 checks minus
the 24 fixture checks (18 fixture-body checks across 5 `TEST` groups plus 6
`REGISTRY_FIXTURE_OK` executions).

The negative gate is part of the release gate:

```powershell
MouseFix\tests\run_tests.ps1 -ExpectedChecks 1
```

Expected: exit code 1 and a `test-gate: FAIL (...)` line naming the mismatch.
A count gate that cannot fail is not a gate.

The 108 groups cover, among others:

- the shell worker queue: submit order, drain on stop, overflow rejection,
  stop timeout keeps resources, no submit after stop;
- the expired-trial menu gating functions (`context_menu_filtering_available`,
  `context_menu_is_filtering_command`) and the trial label fitting its buffer;
- lost-input recovery retry when the injection queue is full;
- a press queued after a drag release being replayed;
- the wheel-reversal latch (block a reversal once, not the whole notch);
- cleanup flushing held releases when the injector stops late;
- the review prompt default button and Esc handling;
- the input-target integrity cache and the cumulative blocked count;
- the startup Store query timeout.

Covered by smoke/manual, not the unit suite: the live tray tooltip text and the
one-time trial-ended tooltip/pending state (`CurrentTooltipId`), balloon "shown"
persistence only after a successful notification (`HandleShellResult`), and the
single-instance hand-off result and its exit budget
(`ActivateExistingInstance`/`INSTANCE_RETRY_ATTEMPTS`) all live in `main.c`,
which is not compiled into the test binary. The hand-off/restart path is
covered by `MouseFix\tests\smoke_test.ps1`; the instance error dialogs, tooltip
text and balloon persistence are covered by the manual checklist (§7 items 1, 8
and 10).

## 2. Release builds and version

```bat
build_release.bat
```

Expected: x64 and ARM64 executables, no errors and no warnings (`/W4 /WX`):

- `MouseFix\bin\x64\Release\MouseFix-x64.exe`
- `MouseFix\bin\arm64\Release\MouseFix-arm64.exe`

`build_release.bat` pins `/p:PreferredToolArchitecture=x64` on both legs: the
default HostX86 `arm64\CL.exe` cannot start on this host and fails with
`TRK0002`; the HostX64 toolset is clean, and the windows-2022 CI runner accepts
the same switch.

Also build `Debug|x64`; it is part of the build gate even though it does not
ship:

```bat
msbuild MouseFix\MouseFix.sln /m /t:Rebuild /p:Configuration=Debug /p:Platform=x64 /v:minimal
```

Expected: 0 warnings, 0 errors. The Release rebuild gate is:

```bat
msbuild MouseFix\MouseFix.sln /m /t:Rebuild /p:Configuration=Release /p:Platform=x64 /p:PreferredToolArchitecture=x64 /v:minimal
```

The executable must report `1.0.14.0`:

```powershell
(Get-Item 'MouseFix\bin\x64\Release\MouseFix-x64.exe').VersionInfo.FileVersion
```

Version consistency: `python tools/check_versions.py` must print `OK: 1.0.14`
and exit 0. `MouseFix/version_defs.h`, `README.md`, `README.zh-CN.md`,
`CHANGELOG.md` and the packaged manifest must all say 1.0.14.

## 3. Packaging

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\package.ps1
```

`package.ps1` refuses a dirty working tree, rebuilds both architectures first
(that is the default; `-NoBuild` exists only for packaging iteration), and then
creates:

- `artifacts\1.0.14.0\MouseFix-1.0.14.0-x64.msix`
- `artifacts\1.0.14.0\MouseFix-1.0.14.0-arm64.msix`
- `artifacts\1.0.14.0\MouseFix-1.0.14.0.msixbundle`
- `artifacts\1.0.14.0\sha256.txt` (version, source commit, bundle hash, and the
  two per-architecture msix hashes)

Expected exit 0. Then pin the bundle hash from `sha256.txt`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\verify.ps1 -ExpectedSha256 <bundle hash from sha256.txt>
```

Expected: `Package verification: PASS`, exit 0. A negative check is required
too: pass a wrong hash and confirm `verify.ps1` exits non-zero and prints
`does not match expected`. Record both the positive and the negative output in
`docs/releases/1.0.14-verification.md`.

`sha256.txt` records the commit it was packaged from (artifact commit X, the
final code/docs commit), so package from a clean tree at X. The evidence
document is then committed afterwards as the docs-only evidence commit Y. Do
not re-package after Y: MSIX bundles are not byte-reproducible, so a new package
would change the hash and leave the hash recorded in the evidence stale.
Running `verify.ps1` at Y is expected to fail its commit-binding check;
re-verify by checking out X. The hash is produced by the `package.ps1` run and
pinned, never claimed reproducible.

## 4. Replay harness (manual/local gate)

```bat
MouseFix\tests\run_replay_harness.bat
MouseFix\tests\run_replay_harness.bat race
```

The harness installs a real `WH_MOUSE_LL` hook and injects real mouse input
into a window it owns, so it needs an interactive desktop. CI only compiles the
harness (`build_harness.bat` is the CI build gate); running it is a manual
local release-checklist step. Expected: exit code 0 and `RESULT: PASS`. Record
the exit code. If the session cannot drive interactive input, record `BLOCKED`
with the reason instead.

## 5. WACK (required, administrator)

```powershell
powershell -File packaging\run-wack.ps1
```

The script refuses to run without an administrator session and finds the bundle
under `artifacts\` by default. Expected `OVERALL_RESULT=PASS`; the report is
written to `artifacts\1.0.14.0\wack\wack.xml`. Record the actual
`OVERALL_RESULT` in the evidence document. If no elevated session is available,
record `BLOCKED (needs elevated session)` and the human step.

## 6. Sideload install + smoke (required, Developer Mode)

```powershell
powershell -File packaging\install-dev.ps1 -Path artifacts\1.0.14.0\MouseFix-1.0.14.0-x64.msix
powershell -File packaging\uninstall-dev.ps1
```

This needs Developer Mode and working Appx package APIs. After install, start
the packaged app and confirm the tray icon comes up and the app quits cleanly;
then uninstall. Record the install/uninstall output. If the session has no
Developer Mode or no package APIs, record `BLOCKED` with the reason.

## 7. Manual UI checklist (required before submission)

Enable WER LocalDumps for `MouseFix-x64.exe` first
(`HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\MouseFix-x64.exe`
with `DumpFolder` and `DumpType = 2`), then run the packaged app on a real
desktop with a real mouse:

1. **Expired-trial state.** With an expired license, open the tray menu.
   Expected: filtering items are greyed out, the menu says filtering is paused,
   and the tooltip says the trial ended; a threshold never looks changeable
   while nothing filters.
2. **Explorer restart.** Restart `explorer.exe` while MouseFix runs. Expected:
   the tray icon comes back, input does not freeze, and a pending trial-ended
   balloon is not lost.
3. **Logon autostart.** Sign out and back in (or use the Startup entry).
   Expected: the icon appears after logon without stalling Explorer.
4. **Lock/unlock.** Lock, unlock, then click once. Expected: the first real
   click is not swallowed and no button is stuck.
5. **Sleep/resume.** Sleep, resume, then click once. Same expected result.
6. **Elevated foreground drag.** Drag inside an administrator window (not the
   UAC secure desktop). Expected: the release passes through, no stuck button,
   and click/wheel filtering still works.
7. **UAC secure desktop (known limitation).** Record only what happens: a
   release on the secure desktop can still be lost (1.0.13 design spec §11 H8);
   this is a known limitation and not a release blocker.
8. **Single-instance hand-off, 10× and slow exit.** Start a new instance
   immediately after Exit, 10 times; each must come up. Also start one while the
   old instance is still exiting. Expected: on failure a clear message names
   the cause (elevated instance, or a process that cannot exit), never a silent
   nothing.
9. **Review prompt keyboard.** When the review prompt appears, the default
   answer is "No thanks" and Esc closes it; Enter takes the default.
10. **First-run balloon.** With fresh settings, the first-run hint appears once.
    If Explorer restarts while the balloon is pending, it is not lost; after it
    is shown it does not appear again.
11. **Menu stability.** Left-click and right-click the tray icon 20+ times in a
    row. Expected: no crash, no new `0xC0000005` WER dump, icon stays put.

If a dump appears, open it and confirm the faulting stack is not in the shell
worker, the hook thread, or the teardown path; stop and report otherwise.

## 8. Not verified (recorded, not faked)

- A real Store purchase / trial-to-full transition needs a Store identity or
  flight; the source exe reports UNKNOWN.
- The original `0xC0000005` tray crash is not reproducible in a sideloaded
  package; it can only be observed by watching a Store flight's WER dumps.
- In-process tray exit from the packaged app needs real package identity.
- The UAC secure desktop / Ctrl+Alt+Del desktops can still lose an UP;
  automatic recovery there is a known limitation (1.0.13 design spec §11 H8).
- CI tag run and artifact upload need a push; they cannot run locally.

## 9. Out of scope

Store submission (Partner Center) is a separate, human-approved step.
