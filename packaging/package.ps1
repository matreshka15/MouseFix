[CmdletBinding()]
param(
    [string]$Version,
    [switch]$AllowDirty,
    [switch]$NoBuild
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$versionHeader = Join-Path $root "MouseFix\version_defs.h"
$manifestTemplate = Join-Path $PSScriptRoot "AppxManifest.template.xml"
$assets = Join-Path $PSScriptRoot "Assets"

# Artifacts must come from the current sources. Rebuild both architectures
# first (incremental) unless the caller is iterating on packaging alone.
if (-not $NoBuild) {
    Push-Location $root
    try {
        & cmd.exe /c build_release.bat
        if ($LASTEXITCODE -ne 0) { throw "build_release.bat failed with exit code $LASTEXITCODE." }
    } finally { Pop-Location }
}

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

function Invoke-Git {
    param([string[]]$Arguments)

    $output = & git -C $root @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "git $($Arguments -join ' ') failed with exit code $LASTEXITCODE."
    }
    return $output
}

function Get-HeadCommit {
    $lines = @(Invoke-Git -Arguments @("rev-parse", "HEAD"))
    $sha = $lines | Where-Object { $_ -match '^[0-9a-f]{40}$' } | Select-Object -First 1
    if (-not $sha) {
        throw "Could not read the git HEAD commit."
    }
    return $sha
}

function Assert-CleanWorkingTree {
    $status = @(Invoke-Git -Arguments @("status", "--porcelain"))
    if ($status.Count -gt 0) {
        Write-Host "Dirty working tree:" -ForegroundColor Yellow
        $status | ForEach-Object { Write-Host "  $_" }
        throw "Working tree is dirty; commit first or pass -AllowDirty"
    }
}

function Invoke-VersionCheck {
    $checker = Join-Path $root "tools\check_versions.py"
    if (-not (Test-Path -LiteralPath $checker -PathType Leaf)) {
        throw "Missing version checker: $checker"
    }
    $python = Get-Command "python" -ErrorAction SilentlyContinue
    if (-not $python) {
        throw "python was not found; $checker needs Python 3."
    }
    & $python.Source $checker --root $root
    if ($LASTEXITCODE -ne 0) {
        throw "Version consistency check failed; see the messages above."
    }
}

$headerVersion = Get-MouseFixVersion -HeaderPath $versionHeader
if (-not $Version) {
    $Version = $headerVersion
}
if ($Version -notmatch '^\d+\.\d+\.\d+\.\d+$') {
    throw "Version must have four numeric parts, for example 1.0.11.0."
}
# A -Version override is a convenience for dry runs only: the artifact must agree
# with the one version source, or its manifest would not match the executables.
if ($Version -ne $headerVersion) {
    throw "Version $Version does not match $versionHeader ($headerVersion)."
}

# Release artifacts have to be traceable to a commit, so refuse to package a
# tree that contains uncommitted work unless the caller explicitly allows it.
# The gate runs before any artifact is created or deleted.
if (-not $AllowDirty) {
    Assert-CleanWorkingTree
}

Invoke-VersionCheck
$headCommit = Get-HeadCommit
Write-Host "Commit: $headCommit"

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

$bundleHash = (Get-FileHash -LiteralPath $bundlePath -Algorithm SHA256).Hash
Write-Host "Created $bundlePath"
Write-Host "SHA256: $bundleHash"

# sha256.txt is the canonical hash record: verify.ps1 pins against it and CI
# uploads it next to the bundle so a downloaded artifact can be checked.
$lines = @(
    "version $Version",
    "commit $headCommit",
    "$bundleHash  $(Split-Path -Leaf $bundlePath)",
    "$((Get-FileHash (Join-Path $artifactRoot "MouseFix-$Version-x64.msix") -Algorithm SHA256).Hash)  MouseFix-$Version-x64.msix",
    "$((Get-FileHash (Join-Path $artifactRoot "MouseFix-$Version-arm64.msix") -Algorithm SHA256).Hash)  MouseFix-$Version-arm64.msix"
)
Set-Content -LiteralPath (Join-Path $artifactRoot "sha256.txt") -Value $lines -Encoding ascii
Write-Host "Wrote $(Join-Path $artifactRoot 'sha256.txt')"
