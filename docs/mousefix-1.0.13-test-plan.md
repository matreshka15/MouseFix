# MouseFix 1.0.13 Test Plan

Source builds only. The Store package must be verified separately on a machine
with package identity; the source exe short-circuits to UNKNOWN.

## 1. Unit tests

```bat
build_test.bat
MouseFix\tests\test_smart_drag_new.exe
```

Expected in a normal Windows account: `Result: 499/499 checks passed in 89
tests`, exit code 0.

Restricted environments (sandboxed CI, locked-down kiosk) that cannot write
`HKCU` skip the 6 registry fixtures instead of failing. In this sandbox the
observed line is `Result: 475/475 checks passed in 89 tests`, with 6
`SKIP: ... (access denied)` lines and exit code 0.

The 499 is 475 observed checks plus the 24 checks that only run when `HKCU` is
writable: 18 checks inside the 6 registry-fixture bodies and the 6
`REGISTRY_FIXTURE_OK` macro `CHECK` executions.

The 89 groups cover, among others:

- `Startup license query times out` — the startup Store query gives up after
  15 s so a hung Store call cannot block the UI or the review prompt.
- The deferred-release gate: a physical release waits behind the injected
  replay and is confirmed before the next press is queued, including
  generation-stamped (`releaseSerial`) stale completions.
- Failure compensation: a failed injection batch releases every affected
  button; a stale completion is a no-op.
- Session/power recovery re-sends releases for buttons that are not IDLE.
- Review prompt timing and the trial-ended / restart hint text.
- Tray text truncation, tray icon retry, and the single-instance lifecycle.

## 2. Release builds and version

```bat
build_release.bat x64
build_release.bat
```

Expected: no errors and no warnings (`/W4 /WX`).

- `MouseFix\bin\x64\Release\MouseFix-x64.exe`
- `MouseFix\bin\arm64\Release\MouseFix-arm64.exe` (from the default x64+ARM64
  build; x86 is no longer part of a release)

The executable must report `1.0.13.0`:

```powershell
(Get-Item 'MouseFix\bin\x64\Release\MouseFix-x64.exe').VersionInfo.FileVersion
```

Also build `Debug|x64` — it is part of the build gate even though it does not
ship.

Version consistency: `MouseFix/version_defs.h`, `README.md`,
`README.zh-CN.md`, `CHANGELOG.md` and the packaged manifest must all say
1.0.13.

## 3. Packaging

```powershell
powershell -File packaging\package.ps1
powershell -File packaging\verify.ps1
```

Expected: `artifacts\1.0.13.0\MouseFix-1.0.13.0-x64.msix`,
`artifacts\1.0.13.0\MouseFix-1.0.13.0-arm64.msix`, and
`artifacts\1.0.13.0\MouseFix-1.0.13.0.msixbundle`; verify passes.

WACK runs in an administrator session:

```powershell
powershell -File packaging\run-wack.ps1
```

Expected: `OVERALL_RESULT=PASS`. The report path and the package SHA256 go into
`docs/releases/1.0.13-verification.md`.

## 4. Packaged smoke test (manual, required before submission)

1. Install the MSIX on Windows 10/11.
2. Enable WER LocalDumps for `MouseFix-x64.exe`:
   `HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\MouseFix-x64.exe`
   with `DumpFolder` and `DumpType = 2`.
3. Open the tray menu (left-click and right-click the icon) 20+ times in a row.
   Expected: no crash, no new `0xC0000005` dump, tray icon stays.
4. Trigger a balloon (for example, let the trial expire, or start a second copy
   so the "already running" balloon appears), then restart Explorer. Expected:
   the icon comes back and a pending trial-ended hint is not lost.
5. Trial/expired machine: buy in the Store while MouseFix is running. Expected:
   the app keeps filtering as trial/expired and the menu and balloon tell the
   user to restart; after a restart, filtering is in the full version and the
   menu state is correct. Do not expect a live switch — runtime re-checks were
   removed in 1.0.13.
6. Exit right after launch: start the app and press Exit within ~1 s. Expected:
   the process is gone within 1 s; it does not wait for a licensed query.
7. Lock/unlock and sleep/resume, then click once. Expected: the first real
   click is not swallowed and no button is stuck.
8. Foreground an administrator window (not the UAC secure desktop) and drag.
   Expected: the release passes through, no stuck button; click and wheel
   filtering still work.
9. Start a new instance immediately after Exit a few times (10×). Expected: no
   silent "nothing happened"; the new instance comes up.
10. English system: open the trial menu. Expected: the text is not truncated.
11. Sign out / shut down and sign back in. Expected: settings are saved and the
    next start has the right state.

If a dump appears, open it and confirm the faulting stack is not in
`store_license.cpp` or the teardown path; stop and report otherwise.

## 5. Not verified (recorded, not faked)

- A real purchase / trial-to-full transition needs a Store identity or flight;
  the source exe reports UNKNOWN. The restart-required flow is covered by unit
  tests and the manual step above only when a real Store license is available.
- The original 0xC0000005 crash is not reproducible in a sideloaded package; it
  can only be observed by watching a Store flight for new dumps.
- In-process tray exit from the packaged app needs real package identity; it was
  already unverified in the 1.0.11 plan.
- UAC secure desktop / Ctrl+Alt+Del desktops can still lose an UP; automatic
  recovery there is a known limitation (spec §11 H8) and is not covered by this
  release.

## 6. Out of scope

Store submission (Partner Center) is a separate, human-approved step.
