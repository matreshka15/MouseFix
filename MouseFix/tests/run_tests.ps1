<#
.SYNOPSIS
    Build and gate the MouseFix unit-test suite on its exact check counts.

.DESCRIPTION
    Runs build_test.bat, then test_smart_drag_new.exe, and fails (exit 1) on:
      - a build or test-executable failure,
      - any "FAIL:" or "failed)" line in the output,
      - a mismatch in tests/checks counts or in the SKIP count.

    Exit codes: 0 = gate passed; 1 = gate failed.

.PARAMETER ExpectedTests
    Number of TEST() groups expected in the "Result:" line.

.PARAMETER ExpectedChecks
    Number of checks expected on a full-account run (no skips). The
    restricted-account form (HKCU writes denied) legitimately skips the six
    registry fixtures, i.e. 24 checks, and is accepted as this value - 24.

.PARAMETER ExpectedSkips
    Number of SKIP: lines expected on a restricted-account run.

.NOTES
    1.0.15 Task 9 locked the counts after the 1.0.15 test additions; the
    final-review fix wave re-locked them, the 1.0.15 UI-polish round
    re-locked them again after the email-URL, two/three-button About layout
    and session-label checks, and the 1.0.15 copy/i18n pass re-locked them
    once more after the copy-spec table, the all-LocId invariant test and the
    zero/negative-day trial test. Task 5 of the same pass re-locked them after
    the shared support email pins and the loc_button_name out-of-range test.
    The defaults are a full-account baseline, never a snapshot of the
    currently running (possibly restricted) account.
#>
param(
    [int]$ExpectedTests = 134,
    [int]$ExpectedChecks = 1239,
    [int]$ExpectedSkips = 6
)

$ErrorActionPreference = "Stop"

# --- count derivation (re-locked by the 1.0.15 copy/i18n pass) ------------------
# $ExpectedTests = 134 TEST() groups: the UI-polish baseline of 130 plus the
#   copy-spec table, the all-LocId invariant test and the zero/negative-day
#   trial test added by the copy/i18n pass, plus the loc_button_name
#   out-of-range test added by Task 5.
# $ExpectedChecks = 1215 restricted-account checks + 24 registry-fixture checks.
#   The 5 registry TEST() groups contribute 18 fixture-body CHECKs in total,
#   and the 6 skipped SKIP: lines each add one REGISTRY_FIXTURE_OK CHECK, so
#   the fixtures cost 18 + 6 = 24 checks that cannot run when the sandbox
#   denies HKCU writes. The restricted form is therefore 1239 - 24 = 1215
#   checks with exactly 6 SKIP: lines; a full-account run is 1239 checks,
#   skips = 0.
$RegistryFixtureChecks = 24

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$buildScript = Join-Path $repoRoot "build_test.bat"
$testExe = Join-Path $PSScriptRoot "test_smart_drag_new.exe"
$outputFile = Join-Path $PSScriptRoot "test_output.txt"

$failureReasons = New-Object 'System.Collections.Generic.List[string]'

function Write-GateSummary {
    param([string[]]$Lines)
    if ($env:GITHUB_STEP_SUMMARY) {
        $Lines | ForEach-Object {
            Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Value $_
        }
    }
}

function Complete-Gate {
    param([bool]$Passed, [string]$ResultLine)
    if ($Passed) {
        Write-Output $ResultLine
        Write-Output "test-gate: PASS"
        if ($env:GITHUB_STEP_SUMMARY) {
            Write-GateSummary @($ResultLine, "test-gate: PASS")
        }
        exit 0
    }

    $detail = $failureReasons -join "; "
    if ($ResultLine) {
        Write-Output $ResultLine
    }
    Write-Output "test-gate: FAIL ($detail)"
    if ($env:GITHUB_STEP_SUMMARY) {
        $summaryLines = @("test-gate: FAIL ($detail)")
        if ($ResultLine) {
            $summaryLines = @($ResultLine) + $summaryLines
        }
        Write-GateSummary $summaryLines
    }
    exit 1
}

# --- build ---------------------------------------------------------------------
Write-Output "== build_test.bat =="
& $buildScript
$buildExit = $LASTEXITCODE
if ($buildExit -ne 0) {
    $failureReasons.Add("build_test.bat exited with code $buildExit") | Out-Null
    Complete-Gate -Passed $false -ResultLine ""
}

if (-not (Test-Path -LiteralPath $testExe -PathType Leaf)) {
    $failureReasons.Add("test executable missing: $testExe") | Out-Null
    Complete-Gate -Passed $false -ResultLine ""
}

# --- run -----------------------------------------------------------------------
Write-Output "== test_smart_drag_new.exe =="
# Windows PowerShell turns redirected native stderr into an ErrorRecord, which
# "Stop" would escalate; the gate classifies failures from the captured text.
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$output = @(& $testExe 2>&1 | ForEach-Object { $_.ToString() })
$testExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
$output | Out-File -LiteralPath $outputFile -Encoding utf8 -Force
$output | Write-Output

if ($testExit -ne 0) {
    $failureReasons.Add("test_smart_drag_new.exe exited with code $testExit") | Out-Null
}

# findstr semantics were case-sensitive: "FAIL:" and "failed)" never match a
# lowercase message, so keep the comparison case-sensitive here.
$failedLines = @($output | Where-Object { $_ -cmatch 'FAIL:' -or $_ -cmatch 'failed\)' })
if ($failedLines.Count -gt 0) {
    $failureReasons.Add("output contains $($failedLines.Count) FAIL line(s), first: $($failedLines[0].Trim())") | Out-Null
}

$match = $null
foreach ($line in $output) {
    $match = [regex]::Match($line, 'Result:\s*(\d+)/(\d+)\s+checks passed in\s+(\d+)\s+tests')
    if ($match.Success) {
        break
    }
}
if (-not $match -or -not $match.Success) {
    $failureReasons.Add("no 'Result: X/Y checks passed in Z tests' line in the output") | Out-Null
    Complete-Gate -Passed $false -ResultLine ""
}

$checks = [int]$match.Groups[1].Value
$denominator = [int]$match.Groups[2].Value
$tests = [int]$match.Groups[3].Value
# The test harness indents SKIP: lines, so match them after leading whitespace.
$skips = @($output | Where-Object { $_ -match '^\s*SKIP:' }).Count

$resultLine = "Result: $checks/$denominator checks passed in $tests tests (skips=$skips)"

if ($checks -ne $denominator) {
    $failureReasons.Add("passed checks ($checks) differ from reported total ($denominator)") | Out-Null
}
if ($tests -ne $ExpectedTests) {
    $failureReasons.Add("tests=$tests, expected $ExpectedTests") | Out-Null
}
if ($skips -eq 0) {
    if ($checks -ne $ExpectedChecks) {
        $failureReasons.Add("full-account checks=$checks, expected $ExpectedChecks") | Out-Null
    }
}
elseif ($skips -eq $ExpectedSkips) {
    # A negative-gate value at or below the fixture cost cannot describe the
    # restricted form (1215 = ExpectedChecks - 24): report the requested value
    # as-is instead of a meaningless negative expectation.
    if ($ExpectedChecks -le $RegistryFixtureChecks) {
        $failureReasons.Add("restricted-account checks=$checks, expected $ExpectedChecks (skips=${skips}: restricted form not applicable)") | Out-Null
    }
    else {
        $restrictedExpected = $ExpectedChecks - $RegistryFixtureChecks
        if ($checks -ne $restrictedExpected) {
            $failureReasons.Add("restricted-account checks=$checks, expected $restrictedExpected (= $ExpectedChecks - $RegistryFixtureChecks) (skips=$skips)") | Out-Null
        }
    }
}
else {
    $failureReasons.Add("skips=$skips, expected 0 or $ExpectedSkips") | Out-Null
}

if ($failureReasons.Count -gt 0) {
    Complete-Gate -Passed $false -ResultLine $resultLine
}
Complete-Gate -Passed $true -ResultLine $resultLine
