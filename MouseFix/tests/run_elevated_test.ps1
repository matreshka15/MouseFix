param(
    [string]$Log = "$PSScriptRoot\elevated_target.log"
)

$ErrorActionPreference = "Stop"
$targetExe = Join-Path $PSScriptRoot "elevated_target.exe"
$harnessExe = Join-Path $PSScriptRoot "elevated_harness.exe"

if (-not (Test-Path $targetExe) -or -not (Test-Path $harnessExe)) {
    throw "Build the harness first: build_harness.bat"
}

Remove-Item $Log -Force -ErrorAction SilentlyContinue
$x = 300
$y = 240

$target = Start-Process -FilePath $targetExe `
    -ArgumentList @("--log", $Log, "--x", $x, "--y", $y) `
    -Verb RunAs -PassThru

$ready = $false
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    if (Test-Path $Log) {
        $content = Get-Content $Log -Raw -ErrorAction SilentlyContinue
        if ($content -match "READY") {
            $ready = $true
            break
        }
    }
}
if (-not $ready) {
    throw "Elevated target did not become ready. The UAC prompt was cancelled or the window failed to start."
}

& $harnessExe $x $y $Log
$harnessExit = $LASTEXITCODE
Start-Sleep -Milliseconds 300

if (-not (Test-Path $Log)) {
    throw "Elevated target log is missing."
}

$content = Get-Content $Log -Raw
Write-Output "--- elevated target log ---"
Write-Output $content.TrimEnd()
Write-Output "harness_exit=$harnessExit"

$hasDown = $content -match "(?m)^DOWN$"
$hasUp = $content -match "(?m)^UP$"
if ($hasDown -and $hasUp) {
    Write-Output "RESULT: PASS"
    exit 0
}

Write-Output "RESULT: FAIL (expected DOWN and UP in the elevated target log)"
exit 1
