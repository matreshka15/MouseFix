[CmdletBinding()]
param(
    [string]$PackagePath,
    [string]$ReportPath
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "WACK must run in an administrator session. Open PowerShell as administrator, then run packaging\run-wack.ps1."
}

function Find-AppCert {
    $candidates = @(
        (Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\App Certification Kit\appcert.exe"),
        (Join-Path $env:ProgramFiles "Windows Kits\10\App Certification Kit\appcert.exe")
    )

    $command = Get-Command "appcert.exe" -ErrorAction SilentlyContinue
    if ($command) {
        $candidates += $command.Source
    }

    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    if (Test-Path -LiteralPath $kitsRoot) {
        Get-ChildItem -LiteralPath $kitsRoot -Directory |
            Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
            Sort-Object { [version]$_.Name } -Descending |
            ForEach-Object {
                $candidates += (Join-Path $_.FullName "x64\appcert.exe")
            }
    }

    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return $candidate
        }
    }

    throw "appcert.exe was not found. Install the Windows App Certification Kit."
}

if (-not $PackagePath) {
    $packages = @(Get-ChildItem -LiteralPath (Join-Path $root "artifacts") -Recurse -Filter "*.msixbundle" -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending)
    if ($packages.Count -eq 0) {
        throw "No MSIX bundle found under artifacts. Run packaging\package.ps1 first."
    }
    $PackagePath = $packages[0].FullName
}

if (-not (Test-Path -LiteralPath $PackagePath -PathType Leaf)) {
    throw "Package does not exist: $PackagePath"
}
$package = Get-Item -LiteralPath $PackagePath
if (-not $ReportPath) {
    $ReportPath = Join-Path $package.Directory.FullName "wack\wack.xml"
}
$reportDirectory = Split-Path -Parent $ReportPath
New-Item -ItemType Directory -Path $reportDirectory -Force | Out-Null
Remove-Item -LiteralPath $ReportPath -Force -ErrorAction SilentlyContinue

$appcert = Find-AppCert
$appcertDirectory = Split-Path -Parent $appcert
$toolVersion = (Get-Item -LiteralPath $appcert).VersionInfo.FileVersion

Write-Output "WACK: $toolVersion"
Write-Output "Package: $($package.FullName)"
Write-Output "Report: $ReportPath"

Push-Location $appcertDirectory
try {
    & $appcert reset
    if ($LASTEXITCODE -ne 0) {
        throw "appcert reset failed with exit code $LASTEXITCODE."
    }

    & $appcert test -appxpackagepath $package.FullName -reportoutputpath $ReportPath
    $testExit = $LASTEXITCODE
}
finally {
    Pop-Location
}

if (-not (Test-Path -LiteralPath $ReportPath -PathType Leaf)) {
    throw "WACK did not create a report. appcert exit code: $testExit."
}

$xml = [xml](Get-Content -LiteralPath $ReportPath -Raw)
$overall = $xml.DocumentElement.GetAttribute("OVERALL_RESULT")
if (-not $overall) {
    throw "WACK report has no OVERALL_RESULT: $ReportPath"
}

Write-Output "OVERALL_RESULT=$overall"
Write-Output "appcert_exit=$testExit"
if ($overall -ne "PASS") {
    exit 1
}
