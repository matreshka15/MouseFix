# MouseFix 1.0.12 Test Plan

Source builds only. The Store package must be verified separately on a machine
with package identity; the source exe short-circuits to UNKNOWN.

## 1. Unit tests

```bat
build_test.bat
MouseFix\tests\test_smart_drag_new.exe
```

Expected: `Result: 311/311 checks passed in 68 tests`, exit code 0.
The new groups cover:

- `Balloon keeps the v4 icon version` — `tray_icon_show_balloon` must leave
  `notify_data.uVersion == NOTIFYICON_VERSION_4` and still send `NIM_MODIFY`.
- `License query is throttled once FULL` — FULL skips re-query inside 6 hours
  and re-queries after it; UNKNOWN / TRIAL / EXPIRED always query.

## 2. Release builds

```bat
build_release.bat
```

Expected: no errors and all three binaries rebuilt.

- `MouseFix\bin\x64\Release\MouseFix-x64.exe`
- `MouseFix\bin\x86\Release\MouseFix-x86.exe`
- `MouseFix\bin\arm64\Release\MouseFix-arm64.exe`

## 3. Packaging

```powershell
powershell -File packaging\package.ps1
```

Expected: `artifacts\1.0.12.0\MouseFix-1.0.12.0-x64.msix`,
`artifacts\1.0.12.0\MouseFix-1.0.12.0-arm64.msix`, and
`artifacts\1.0.12.0\MouseFix-1.0.12.0.msixbundle`.
(The script packages x64 and arm64, which are the Store bundle architectures.)

## 4. Packaged smoke test (manual, required before submission)

1. Install the MSIX on Windows 10/11.
2. Enable WER LocalDumps for `MouseFix-x64.exe`:
   `HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\MouseFix-x64.exe`
   with `DumpFolder` and `DumpType = 2`.
3. Open the tray menu (left-click and right-click the icon) 20+ times in a row.
   Expected: no crash, no new `0xC0000005` dump, tray icon stays.
4. Trigger a balloon (for example start a second copy so the "already running"
   balloon appears), then restart Explorer. Expected: the icon comes back.
5. Trial machine: buy while MouseFix is open. Expected: filtering stays in the
   full version without a restart.

If a dump appears, open it and confirm the faulting stack is not in
`store_license.cpp`; stop and report otherwise.

## 5. Out of scope

Store submission (Partner Center) is a separate, human-approved step.
