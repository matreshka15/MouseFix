[CmdletBinding()]
param(
    [string]$Version,
    [string]$ExpectedSha256
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$versionHeader = Join-Path $root "MouseFix\version_defs.h"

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

function Read-Xml {
    param([string]$FilePath)
    return [xml](Get-Content -LiteralPath $FilePath -Raw)
}

if (-not $Version) {
    $Version = Get-MouseFixVersion -HeaderPath $versionHeader
}

$headCommit = Get-HeadCommit
Write-Output "Commit: $headCommit"

$artifactRoot = Join-Path $root "artifacts\$Version"
$checkRoot = Join-Path $artifactRoot "verify"
$x64Package = Join-Path $artifactRoot "MouseFix-$Version-x64.msix"
$armPackage = Join-Path $artifactRoot "MouseFix-$Version-arm64.msix"
$bundlePath = Join-Path $artifactRoot "MouseFix-$Version.msixbundle"

foreach ($required in @($x64Package, $armPackage, $bundlePath)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Missing package: $required"
    }
}

$makeappx = Find-MakeAppx
Remove-Item -LiteralPath $checkRoot -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Path $checkRoot -Force | Out-Null

$expectedIdentity = "CodingTech.MouseFix"
$expectedPublisher = "CN=3D0C9D3C-C5DE-4056-8001-2EA3CFF5AF3A"
$assetNames = @(
    "Square150x150Logo.png",
    "Square310x310Logo.png",
    "Square44x44Logo.png",
    "StoreLogo.png",
    "Wide310x150Logo.png"
)

foreach ($architecture in @("x64", "arm64")) {
    $package = if ($architecture -eq "x64") { $x64Package } else { $armPackage }
    $unpacked = Join-Path $checkRoot $architecture
    Invoke-Checked -FilePath $makeappx -Arguments @("unpack", "/p", $package, "/d", $unpacked, "/o")

    $manifestPath = Join-Path $unpacked "AppxManifest.xml"
    if (-not (Test-Path -LiteralPath $manifestPath)) {
        throw "Unpacked package has no AppxManifest.xml: $package"
    }

    $manifest = Read-Xml -FilePath $manifestPath
    $identity = $manifest.SelectSingleNode("/*[local-name()='Package']/*[local-name()='Identity']")
    if (-not $identity) {
        throw "Package identity is missing in $package"
    }
    if ($identity.Name -ne $expectedIdentity) {
        throw "Package identity drifted: $($identity.Name)"
    }
    if ($identity.Publisher -ne $expectedPublisher) {
        throw "Package publisher drifted: $($identity.Publisher)"
    }
    if ($identity.Version -ne $Version) {
        throw "Package version is $($identity.Version), expected $Version"
    }
    if ($identity.ProcessorArchitecture -ne $architecture) {
        throw "Package architecture is $($identity.ProcessorArchitecture), expected $architecture"
    }

    $expectedExe = "MouseFix-$architecture.exe"
    $application = $manifest.SelectSingleNode("/*[local-name()='Package']/*[local-name()='Applications']/*[local-name()='Application']")
    if (-not $application -or $application.Executable -ne $expectedExe) {
        throw "Application executable is wrong in $package"
    }

    $startup = $manifest.SelectSingleNode("//*[local-name()='StartupTask']")
    if (-not $startup) {
        throw "StartupTask is missing in $package"
    }
    $startupExtension = $startup.ParentNode
    if ($startupExtension.Executable -ne $expectedExe) {
        throw "StartupTask executable is wrong in $package"
    }

    $languages = @($manifest.SelectNodes("//*[local-name()='Resources']/*[local-name()='Resource']") |
        ForEach-Object { $_.Language })
    if (($languages -notcontains "en-us") -or ($languages -notcontains "zh-cn")) {
        throw "Package languages are incomplete: $($languages -join ', ')"
    }

    $exePath = Join-Path $unpacked $expectedExe
    if (-not (Test-Path -LiteralPath $exePath)) {
        throw "Packaged exe is missing: $exePath"
    }
    $versionInfo = (Get-Item -LiteralPath $exePath).VersionInfo
    if ($versionInfo.FileVersion -ne $Version -or $versionInfo.ProductVersion -ne $Version) {
        throw "Packaged exe version is wrong: $($versionInfo.FileVersion)"
    }
    if ($versionInfo.CompanyName -ne "CodingTech") {
        throw "Packaged exe CompanyName is wrong: $($versionInfo.CompanyName)"
    }
    if ($versionInfo.OriginalFilename -ne $expectedExe) {
        throw "Packaged exe OriginalFilename is wrong: $($versionInfo.OriginalFilename)"
    }

    $sourceExe = Join-Path $root "MouseFix\bin\$architecture\Release\$expectedExe"
    $packedHash = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash
    $sourceHash = (Get-FileHash -LiteralPath $sourceExe -Algorithm SHA256).Hash
    if ($packedHash -ne $sourceHash) {
        throw "Packaged exe does not match the current build: $expectedExe"
    }

    if (-not (Test-Path -LiteralPath (Join-Path $unpacked "LICENSE"))) {
        throw "LICENSE is missing from $package"
    }
    foreach ($assetName in $assetNames) {
        if (-not (Test-Path -LiteralPath (Join-Path $unpacked "Assets\$assetName"))) {
            throw "Missing asset $assetName in $package"
        }
    }
}

$bundleCheck = Join-Path $checkRoot "bundle"
Invoke-Checked -FilePath $makeappx -Arguments @("unbundle", "/p", $bundlePath, "/d", $bundleCheck, "/o")
$bundleManifest = Read-Xml -FilePath (Join-Path $bundleCheck "AppxMetadata\AppxBundleManifest.xml")
$bundleIdentity = $bundleManifest.SelectSingleNode("/*[local-name()='Bundle']/*[local-name()='Identity']")
if (-not $bundleIdentity -or $bundleIdentity.Name -ne $expectedIdentity) {
    throw "Bundle identity is wrong."
}
if ($bundleIdentity.Version -ne $Version) {
    throw "Bundle version is $($bundleIdentity.Version), expected $Version"
}

$bundlePackages = @($bundleManifest.SelectNodes("//*[local-name()='Package']"))
$bundleArchitectures = @($bundlePackages | ForEach-Object { $_.Architecture })
if (($bundleArchitectures -notcontains "x64") -or ($bundleArchitectures -notcontains "arm64")) {
    throw "Bundle architectures are incomplete: $($bundleArchitectures -join ', ')"
}
foreach ($package in $bundlePackages) {
    if ($package.Version -ne $Version) {
        throw "Bundle contains a package with version $($package.Version), expected $Version"
    }
}

$bundleHash = (Get-FileHash -LiteralPath $bundlePath -Algorithm SHA256).Hash

# A pinned hash makes verification meaningful for a published artifact: the
# caller can assert the exact bundle it expects, and sha256.txt (written by
# package.ps1) must always agree with the file on disk.
$expectedHash = if ($ExpectedSha256) { $ExpectedSha256.Trim() } else { "" }
if ($expectedHash -and ($bundleHash -ne $expectedHash.ToUpperInvariant())) {
    throw "Bundle hash $bundleHash does not match expected $ExpectedSha256."
}
$sumPath = Join-Path $artifactRoot "sha256.txt"
if (Test-Path -LiteralPath $sumPath) {
    $sumText = Get-Content -LiteralPath $sumPath -Raw
    # Match the recorded bundle line exactly (hash + MouseFix-<version>.msixbundle)
    # so an unrelated or wrong-version entry cannot satisfy the check.
    $expectedBundleLine = "$bundleHash  MouseFix-$Version.msixbundle"
    $sumLines = @($sumText -split "\r?\n")
    if ($sumLines -notcontains $expectedBundleLine) {
        throw "sha256.txt does not record the bundle hash for MouseFix-$Version.msixbundle."
    }
    # sha256.txt is only trustworthy when it was produced from the current
    # HEAD: a stale-but-self-consistent artifact set must not verify.
    $commitMatch = [regex]::Match($sumText, "(?m)^commit ([0-9a-f]{40})\r?$")
    if (-not $commitMatch.Success) {
        throw "sha256.txt does not record the commit it was built from."
    }
    $recordedCommit = $commitMatch.Groups[1].Value
    if ($recordedCommit -ne $headCommit) {
        throw "sha256.txt was built from $recordedCommit, current HEAD is $headCommit"
    }
}

Write-Output "Package verification: PASS"
Write-Output "Bundle: $bundlePath"
Write-Output "SHA256: $bundleHash"
