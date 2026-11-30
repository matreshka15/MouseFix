[CmdletBinding()]
param(
    [string]$Path,
    [ValidateSet("StartupFolder", "Registry")]
    [string]$Method = "StartupFolder",
    [switch]$Remove
)

$ErrorActionPreference = "Stop"

$startupFolder = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Startup"
$shortcutPath = Join-Path $startupFolder "MouseFix.lnk"
$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$runName = "MouseFix"

function Remove-MouseFixStartup {
    $removed = $false

    if (Test-Path -LiteralPath $shortcutPath) {
        Remove-Item -LiteralPath $shortcutPath -Force
        Write-Host "Removed the Startup folder shortcut."
        $removed = $true
    }

    if (Get-ItemProperty -Path $runKey -Name $runName -ErrorAction SilentlyContinue) {
        Remove-ItemProperty -Path $runKey -Name $runName -Force
        Write-Host "Removed the HKCU Run entry."
        $removed = $true
    }

    if (-not $removed) {
        Write-Host "No MouseFix startup entry was found."
    }
}

if ($Remove) {
    Remove-MouseFixStartup
    exit 0
}

if (-not $Path) {
    $architecture = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString().ToLowerInvariant()
    switch ($architecture) {
        "amd64" { $architecture = "x64" }
        "x86"   { $architecture = "x86" }
        "arm64" { $architecture = "arm64" }
        default {
            throw "Unsupported Windows architecture: $architecture. Pass -Path explicitly."
        }
    }

    $candidate = Join-Path $PSScriptRoot "MouseFix-$architecture.exe"
    if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) {
        throw "Could not find $candidate. Put the script next to the exe or pass -Path."
    }
    $Path = $candidate
}

$fullPath = [System.IO.Path]::GetFullPath($Path)
if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
    throw "The executable does not exist: $fullPath"
}
if ([System.IO.Path]::GetExtension($fullPath) -ne ".exe") {
    throw "Expected an .exe file: $fullPath"
}

if ($Method -eq "StartupFolder") {
    if (-not (Test-Path -LiteralPath $startupFolder)) {
        New-Item -ItemType Directory -Path $startupFolder -Force | Out-Null
    }

    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($shortcutPath)
    $shortcut.TargetPath = $fullPath
    $shortcut.WorkingDirectory = Split-Path -Parent $fullPath
    $shortcut.Description = "MouseFix"
    $shortcut.Save()
    Write-Host "MouseFix will start from the Startup folder."
}
else {
    $quotedPath = '"' + $fullPath + '"'
    Set-ItemProperty -Path $runKey -Name $runName -Value $quotedPath -Force
    Write-Host "MouseFix will start from HKCU Run."
}

Write-Host "Executable: $fullPath"
Write-Host "To undo: .\add_to_startup.ps1 -Remove"
