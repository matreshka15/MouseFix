[CmdletBinding()]
param(
    [string]$Version
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$versionHeader = Join-Path $root "MouseFix\version_defs.h"
$manifestTemplate = Join-Path $PSScriptRoot "AppxManifest.template.xml"
$assets = Join-Path $PSScriptRoot "Assets"

function Get-MouseFixVersion {
    param([string]$HeaderPath)

    $text = Get-Content -LiteralPath $HeaderPath -Raw
    $major = [regex]::Match($text, '#define\s+APP_VERSION_MAJOR\s+(\d+)').Groups[1].Value
    $minor = [regex]::Match($text, '#define\s+APP_VERSION_MINOR\s+(\d+)').Groups[1].Value
    $patch = [regex]::Match($text, '#define\s+APP_VERSION_PATCH\s+(\d+)').Groups[1].Value
    if (-not $major -or -not $minor -or -not $patch) {
        throw "Could not read the version from $HeaderPath"
    }
    return "$major.$minor.$patch.0"
}

function Find-MakeAppx {
    $command = Get-Command "makeappx.exe" -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    if (-not (Test-Path -LiteralPath $kitsRoot)) {
        throw "makeappx.exe was not found. Install the Windows SDK."
    }

    $versions = Get-ChildItem -LiteralPath $kitsRoot -Directory |
        Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
        Sort-Object { [version]$_.Name } -Descending
    foreach ($versionDirectory in $versions) {
        $candidate = Join-Path $versionDirectory.FullName "x64\makeappx.exe"
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }

    throw "makeappx.exe was not found under $kitsRoot."
}

function Invoke-Checked {
    param(
        [string]$FilePath,
        [string[]]$Arguments
    )

    & $FilePath @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$FilePath failed with exit code $LASTEXITCODE."
    }
}

if (-not $Version) {
    $Version = Get-MouseFixVersion -HeaderPath $versionHeader
}
if ($Version -notmatch '^\d+\.\d+\.\d+\.\d+$') {
    throw "Version must have four numeric parts, for example 1.0.11.0."
}

$makeappx = Find-MakeAppx
$artifactRoot = Join-Path $root "artifacts\$Version"
$stagingRoot = Join-Path $artifactRoot "staging"
$bundleSource = Join-Path $artifactRoot "bundle"
$template = Get-Content -LiteralPath $manifestTemplate -Raw
$utf8 = New-Object System.Text.UTF8Encoding($false)

Remove-Item -LiteralPath $artifactRoot -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Path $stagingRoot, $bundleSource -Force | Out-Null

foreach ($architecture in @("x64", "arm64")) {
    $exeName = "MouseFix-$architecture.exe"
    $exePath = Join-Path $root "MouseFix\bin\$architecture\Release\$exeName"
    if (-not (Test-Path -LiteralPath $exePath)) {
        throw "Missing $exePath. Run build_release.bat first."
    }

    $destination = Join-Path $stagingRoot $architecture
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    Copy-Item -LiteralPath $exePath -Destination (Join-Path $destination $exeName) -Force
    Copy-Item -LiteralPath (Join-Path $root "LICENSE") -Destination (Join-Path $destination "LICENSE") -Force
    Copy-Item -LiteralPath $assets -Destination (Join-Path $destination "Assets") -Recurse -Force

    $manifest = $template.Replace("@VERSION@", $Version).Replace("@ARCH@", $architecture).Replace("@EXE@", $exeName)
    [System.IO.File]::WriteAllText((Join-Path $destination "AppxManifest.xml"), $manifest, $utf8)

    $packagePath = Join-Path $artifactRoot "MouseFix-$Version-$architecture.msix"
    Invoke-Checked -FilePath $makeappx -Arguments @("pack", "/d", $destination, "/p", $packagePath, "/o")
    Copy-Item -LiteralPath $packagePath -Destination $bundleSource -Force
}

$bundlePath = Join-Path $artifactRoot "MouseFix-$Version.msixbundle"
Invoke-Checked -FilePath $makeappx -Arguments @("bundle", "/d", $bundleSource, "/p", $bundlePath, "/bv", $Version, "/o")

Write-Host "Created $bundlePath"
