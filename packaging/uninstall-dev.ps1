[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$manifestTemplate = Join-Path $PSScriptRoot "AppxManifest.template.xml"

function Get-ManifestIdentity {
    param([string]$TemplatePath)

    if (-not (Test-Path -LiteralPath $TemplatePath -PathType Leaf)) {
        throw "Missing manifest template: $TemplatePath"
    }
    $xml = [xml](Get-Content -LiteralPath $TemplatePath -Raw)
    $identity = $xml.SelectSingleNode("/*[local-name()='Package']/*[local-name()='Identity']")
    if (-not $identity) {
        throw "Could not read the package identity from $TemplatePath"
    }
    return $identity
}

# The manifest template is the source of truth for the package identity, so an
# uninstall always targets the family this repository packages. PackageFamilyName
# is <Identity Name>_<PublisherId hash>; Windows computes the hash, so read the
# registered family from the installed package instead of hardcoding it.
$identity = Get-ManifestIdentity -TemplatePath $manifestTemplate
try {
    $installed = @(Get-AppxPackage -Name $identity.Name -ErrorAction Stop)
}
catch {
    throw "Could not query installed Appx packages ($($_.Exception.Message)). Run this from a normal interactive PowerShell in your own user account; restricted or sandboxed sessions can deny the Appx package APIs."
}

if ($installed.Count -eq 0) {
    Write-Output "MouseFix is not installed for this user (identity: $($identity.Name))."
    exit 0
}

foreach ($appx in $installed) {
    if ($appx.Status -ne "Ok") {
        Write-Output "Warning: $($appx.PackageFullName) status is $($appx.Status); removing anyway."
    }
    Write-Output "Removing: $($appx.PackageFullName)"
    Write-Output "PackageFamilyName: $($appx.PackageFamilyName)"
    try {
        Remove-AppxPackage -Package $appx.PackageFullName -ErrorAction Stop
    }
    catch {
        throw "Could not remove $($appx.PackageFullName). Exit MouseFix from the tray (or stop MouseFix-x64.exe / MouseFix-arm64.exe) and run packaging\\uninstall-dev.ps1 again. $($_.Exception.Message)"
    }
}

$remaining = @(Get-AppxPackage -Name $identity.Name -ErrorAction SilentlyContinue)
if ($remaining.Count -gt 0) {
    throw "MouseFix is still registered after removal: $($remaining.PackageFullName -join ', ')"
}

Write-Output "Uninstalled $($identity.Name) for this user."
Write-Output "Settings kept in HKCU are not removed by a package uninstall."
