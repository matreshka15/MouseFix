# MouseFix 1.0.11 test plan

Date: 2026-11-30

Repository: `C:\Users\Admin\Desktop\ideas\MouseFix_Clean`

## Release scope

- Stop Smart Drag from holding a release when Windows cannot inject it into the target.
- Keep injection-thread and queue resources consistent on timeout.
- Retry tray creation after Explorer restarts and remove half-added icons.
- Re-check the Store license from the tray menu and allow purchase during the trial.
- Keep the legacy migration value when settings cannot be saved, and report the failure.
- Ask for a review only after 200 filtered clicks.
- Open the Store review page directly; the native rate-and-review API is no longer called.
- Size the threshold box with the monitor DPI.
- Make the startup script architecture-aware and safe with paths containing spaces.
- Build and verify the MSIX bundle from this repository.

## Environment

- Windows 11 Home China 10.0.26200.9974, x64.
- Visual Studio 2022, MSVC 14.36, Windows SDK 10.0.22621.0.
- Tests must run while the desktop is idle. The real-input harness treats input during startup as user input.

## Results

### Unit tests

Command:

```bat
build_test.bat
MouseFix\tests\test_smart_drag_new.exe
```

Result: `304/304 checks passed in 66 tests`, exit code 0.

Covered additions:

- unsafe target passes long-press and moved releases;
- safe target still enters `CONFIRMING`;
- delayed worker timeout keeps event and critical sections alive;
- queue overflow preserves CONFIRMING, gated, disable, Smart Drag and reset releases for retry;
- tray add, set-version and restore failures;
- Store purchase transition;
- settings round-trip, missing values, legacy migration, read-only save and malformed value;
- no review prompt without filtered clicks;
- 96/144/192 DPI layout.

### Release builds

Command:

```bat
build_release.bat
```

Result: x64, x86 and ARM64 all built. Version resources are `1.0.11.0`; `CompanyName` is `CodingTech`.

### Real input replay

Commands:

```bat
build_harness.bat
cd MouseFix\tests
replay_harness.exe basic
replay_harness.exe race
```

Result with an idle desktop: `basic=0 race=0`.

Two earlier `basic` runs were invalid because a physical click arrived before the driver started. The log showed an extra `passed down` before `driver: drag down`; those runs were discarded. A clean rerun passed.

### Elevated target

The current shell is not elevated. The user-approved elevated target run produced this log:

```text
READY
DOWN
UP
DOWN
UP
TIMEOUT
EXITING
```

An extra DOWN/UP pair is present after the harness pair. The target received the required DOWN and UP, and no stuck button remained. The exact test runner exit text was not captured, so this is recorded as target-log evidence rather than a captured `RESULT: PASS` line.

### Smoke test

Command:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File MouseFix\tests\smoke_test.ps1
```

The first final run exposed an intermittent shutdown access violation (`0xC0000005`). Windows Application Error events mapped the fault offset to `StoreContext::GetDefault()` inside the C++/WinRT Store license query. The unpackaged source exe has no package identity, and this Store API can access-violate before C++ exceptions can catch it.

Fix: `store_license_query` checks `GetCurrentPackageFullName` first. Without package identity it returns `UNKNOWN` and never enters the Store projection. The review action now opens the Store review URL directly; the native rate-and-review call was removed.

Result after the fix: x64 smoke passed eight consecutive runs. Each run covered first instance alive, second instance exit, hidden window discovery, `WM_CLOSE`, exit code 0, and no leftover process. An earlier failed smoke run left a process behind; the script now closes both processes in `finally`.

### Real tray menu Exit

The Windows taskbar is a shell surface that KimiCU does not operate by design. With user authorization, the actual tray button was invoked through UI Automation, then the real tray menu was opened and its last item, Exit, was selected through MSAA. This is not `PostMessage(WM_CLOSE)`.

- 10 normal runs: PASS, exit code 0 each time.
- 3 runs with 300 ms startup delay: PASS, exit code 0 each time.
- Each run opened the tray menu, which also exercises the menu-triggered license refresh path.
- No new MouseFix Application Error event was recorded during either batch.
- No MouseFix process was left behind.
- The temporary `HKCU\Software\MouseFix` state and temporary tray visibility flag used for testing were restored.

The packaged app was not installed by WACK, so packaged-process tray Exit remains unverified.

### Startup script

Tested from `%TEMP%\MouseFix Startup Test`, a path containing spaces.

- `-Method Registry` wrote a quoted executable path.
- `-Method StartupFolder` created a shortcut with the exact target.
- `-Remove` cleared both entries.
- Existing startup entries were backed up and restored.

### MSIX package

Commands:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\package.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\verify.ps1
```

Result: `Package verification: PASS`.

Bundle:

```text
artifacts\1.0.11.0\MouseFix-1.0.11.0.msixbundle
SHA256: EC01D8B679059062E793297108CE424C2BD3F41102CC2D392C8A4329F19D2567
```

The verifier unpacks both packages, unbundles the bundle, and checks identity, publisher, version, architecture, executable names, StartupTask endpoints, languages, five store assets, LICENSE, exe version resources, and packaged/source SHA-256 equality.

### Windows App Certification Kit

Tool:

```text
C:\Program Files (x86)\Windows Kits\10\App Certification Kit\appcert.exe
10.0.22621.1778 (WinBuild.160101.0800)
```

Command, run from an administrator session:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\run-wack.ps1 `
  -PackagePath artifacts\1.0.11.0\MouseFix-1.0.11.0.msixbundle
```

Report: `artifacts\1.0.11.0\wack\wack.xml`

Result:

```text
OVERALL_RESULT=PASS
APP_NAME=CodingTech.MouseFix
APP_VERSION=1.0.11.0
PARTIAL_RUN=FALSE
appcert_exit=0
```

The bundle path was accepted; no x64 fallback was needed. WACK did not install `CodingTech.MouseFix`, so no test package needed removal. No MouseFix process remained after the run.

### CI

Added `.github/workflows/windows.yml` for Windows 2022: unit tests, three architectures, package and verify. It has not run on GitHub yet.

## Not verified

- Real Microsoft Store trial expiry and a real purchase followed by the menu-triggered recheck.
- Real Explorer restart with a failed `NIM_ADD` followed by the retry timer. Unit tests use a shell stub.
- ARM64 runtime behavior; only build and package were checked.
- Packaged-process tray Exit. WACK did not leave the app installed.
- Manual 100/150/200% dual-monitor visual check. DPI layout math is unit-tested; the real dialog was not exercised on a mixed-DPI desktop.
- Real worn-switch chatter distribution and MouseInc behavior.
- CI execution and Store signing/submission.

These remain release checks where the environment is available. They are not recorded as passing.
