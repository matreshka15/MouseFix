param(
    [string]$Exe = "$PSScriptRoot\..\..\MouseFix\bin\x64\Release\MouseFix-x64.exe"
)

$ErrorActionPreference = "Stop"
$regKey = "HKCU:\Software\MouseFix"
$backup = Join-Path $env:TEMP "mousefix-smoke-registry.backup.reg"
$hadKey = Test-Path $regKey
$first = $null
$second = $null

if (-not (Test-Path -LiteralPath $Exe)) {
    throw "MouseFix executable is missing: $Exe"
}

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class MouseFixSmokeNative {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string windowName);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);
}
"@

try {
    if ($hadKey) {
        & reg export "HKCU\Software\MouseFix" $backup /y | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "Could not back up HKCU\Software\MouseFix."
        }
    }

    $first = Start-Process -FilePath $Exe -PassThru
    Start-Sleep -Seconds 3
    $first.Refresh()
    if ($first.HasExited) {
        throw "MouseFix exited during startup with code $($first.ExitCode)."
    }
    Write-Output "first instance alive"

    $second = Start-Process -FilePath $Exe -PassThru
    Start-Sleep -Seconds 3
    $second.Refresh()
    if (-not $second.HasExited -or $second.ExitCode -ne 0) {
        throw "The second instance did not exit cleanly."
    }
    Write-Output "second instance exited"

    $window = [MouseFixSmokeNative]::FindWindow("MouseDebouncerWndClass", [NullString]::Value)
    if ($window -eq [IntPtr]::Zero) {
        throw "MouseFix window was not found."
    }
    [MouseFixSmokeNative]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    if (-not $first.WaitForExit(5000)) {
        Stop-Process -Id $first.Id -Force
        throw "MouseFix did not exit after WM_CLOSE."
    }
    if ($first.ExitCode -ne 0) {
        throw "MouseFix exited with code $($first.ExitCode)."
    }
    Write-Output "single instance and WM_CLOSE: PASS"

    # Restart hand-off: a launch that races a copy on its way out must take
    # over instead of exiting quietly. Close the old copy and start the new
    # one immediately, then check that the new copy is alive and owns the
    # window, and that it still closes cleanly.
    $first = Start-Process -FilePath $Exe -PassThru
    Start-Sleep -Seconds 2
    $window = [MouseFixSmokeNative]::FindWindow("MouseDebouncerWndClass", [NullString]::Value)
    if ($window -eq [IntPtr]::Zero) {
        throw "MouseFix window was not found before the restart hand-off."
    }
    [MouseFixSmokeNative]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    $second = Start-Process -FilePath $Exe -PassThru
    $window = [IntPtr]::Zero
    $windowPid = [uint32]0
    for ($i = 0; $i -lt 50; $i++) {
        Start-Sleep -Milliseconds 100
        $second.Refresh()
        if ($second.HasExited) {
            throw "The restarted instance exited with code $($second.ExitCode) instead of taking over."
        }
        $candidate = [MouseFixSmokeNative]::FindWindow("MouseDebouncerWndClass", [NullString]::Value)
        if ($candidate -ne [IntPtr]::Zero) {
            # During a slow shutdown the class can still name the dying old
            # window. Only accept a window owned by the restarted process.
            [MouseFixSmokeNative]::GetWindowThreadProcessId($candidate, [ref]$windowPid) | Out-Null
            if ($windowPid -eq $second.Id) {
                $window = $candidate
                break
            }
        }
    }
    if ($window -eq [IntPtr]::Zero) {
        throw "The restarted MouseFix window was not found within 5 seconds."
    }
    Write-Output "restart handoff second instance alive"
    [MouseFixSmokeNative]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    if (-not $second.WaitForExit(5000)) {
        Stop-Process -Id $second.Id -Force
        throw "The restarted MouseFix did not exit after WM_CLOSE."
    }
    if ($second.ExitCode -ne 0) {
        throw "The restarted MouseFix exited with code $($second.ExitCode)."
    }
    Write-Output "restart handoff: PASS"
}
finally {
    if ($first -and -not $first.HasExited) {
        Stop-Process -Id $first.Id -Force -ErrorAction SilentlyContinue
    }
    if ($second -and -not $second.HasExited) {
        Stop-Process -Id $second.Id -Force -ErrorAction SilentlyContinue
    }
    if ($hadKey) {
        & reg import $backup | Out-Null
        Remove-Item -LiteralPath $backup -Force -ErrorAction SilentlyContinue
    }
    else {
        Remove-Item -LiteralPath $regKey -Recurse -Force -ErrorAction SilentlyContinue
    }
}
