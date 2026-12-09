[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Path
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$manifestTemplate = Join-Path $PSScriptRoot "AppxManifest.template.xml"
$unlockKey = "HKLM:\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock"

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

function Test-DeveloperMode {
    # Sideloading an unsigned package requires Developer Mode. The registry value
    # is what Settings writes; on Windows 11 the settings page is under
    # Privacy & security > For developers, on Windows 10 under
    # Update & Security > For developers.
    $value = (Get-ItemProperty -LiteralPath $unlockKey -Name "AllowDevelopmentWithoutDevLicense" -ErrorAction SilentlyContinue).AllowDevelopmentWithoutDevLicense
    return ($value -eq 1)
}

$package = Resolve-Path -LiteralPath $Path -ErrorAction SilentlyContinue
if (-not $package) {
    throw "Package does not exist: $Path"
}
$packageItem = Get-Item -LiteralPath $package
$allowedExtensions = @(".msix", ".msixbundle", ".appx", ".appxbundle")
if ($allowedExtensions -notcontains $packageItem.Extension.ToLowerInvariant()) {
    throw "Not a Windows app package (expected .msix, .msixbundle, .appx or .appxbundle): $($packageItem.FullName)"
}

$identity = Get-ManifestIdentity -TemplatePath $manifestTemplate

if (-not (Test-DeveloperMode)) {
    throw @"
Developer Mode is required to install an unsigned MouseFix package.

Enable it first:
  Windows 11: Settings > Privacy & security > For developers > Developer Mode
  Windows 10: Settings > Update & Security > For developers > Developer mode

Or, from an administrator PowerShell:
  New-Item -Path '$unlockKey' -Force | Out-Null
  New-ItemProperty -Path '$unlockKey' -Name AllowDevelopmentWithoutDevLicense -PropertyType DWord -Value 1 -Force

Then run this script again. For a signed Store build use Add-AppxPackage without
-AllowUnsigned instead of this helper.
"@
}

Write-Output "Installing: $($packageItem.FullName)"
Write-Output "Identity: $($identity.Name) $($identity.Version) $($identity.ProcessorArchitecture)"
Write-Output "Mode: unsigned sideload (Add-AppxPackage -AllowUnsigned)"

Add-AppxPackage -Path $packageItem.FullName -AllowUnsigned

try {
    $installed = @(Get-AppxPackage -Name $identity.Name -ErrorAction Stop)
}
catch {
    throw "Add-AppxPackage returned but the installed package could not be queried ($($_.Exception.Message)). Run this from a normal interactive PowerShell in your own user account; restricted or sandboxed sessions can deny the Appx package APIs."
}
if ($installed.Count -eq 0) {
    throw "Add-AppxPackage did not fail, but $($identity.Name) is not registered for this user."
}

foreach ($appx in $installed) {
    Write-Output "Installed: $($appx.PackageFullName)"
    Write-Output "PackageFamilyName: $($appx.PackageFamilyName)"
}

Write-Output "Launch MouseFix from the Start menu. The manifest enables a startup task,"
Write-Output "so the app also starts at the next sign-in."
Write-Output "Uninstall with: powershell -File packaging\\uninstall-dev.ps1"
