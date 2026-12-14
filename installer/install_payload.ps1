# EverythingVS v3.5.0 - Built-in Windows Installer Payload (used by IExpress .exe)
param([switch]$Uninstall)

$ErrorActionPreference = "Stop"
$AppName   = "EverythingVS"
$Version   = "3.5.0"
$InstallDir = Join-Path $env:ProgramFiles $AppName
$ExePath   = Join-Path $InstallDir "EverythingVS.exe"
$RegKey    = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\EverythingVS"

# Elevate if needed
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    $argList = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    if ($Uninstall) { $argList += " -Uninstall" }
    Start-Process powershell.exe -Verb RunAs -ArgumentList $argList -Wait
    exit 0
}

if ($Uninstall) {
    Get-Process -Name "EverythingVS" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 300
    Remove-Item "$env:Public\Desktop\EverythingVS.lnk" -Force -ErrorAction SilentlyContinue
    Remove-Item "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\EverythingVS.lnk" -Force -ErrorAction SilentlyContinue
    Remove-Item $RegKey -Force -ErrorAction SilentlyContinue
    Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue
    Add-Type -AssemblyName PresentationFramework
    [System.Windows.MessageBox]::Show("EverythingVS has been uninstalled cleanly.", "EverythingVS Uninstaller", "OK", "Information") | Out-Null
    exit 0
}

Get-Process -Name "EverythingVS" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
$SrcDir = Split-Path -Parent $PSCommandPath

Copy-Item (Join-Path $SrcDir "EverythingVS.exe") $ExePath -Force
if (-not (Test-Path (Join-Path $InstallDir "Everything.ini"))) {
    Copy-Item (Join-Path $SrcDir "Everything.ini") (Join-Path $InstallDir "Everything.ini") -Force
}
Copy-Item $PSCommandPath (Join-Path $InstallDir "uninstall.ps1") -Force

# Create Desktop & Start Menu Shortcuts
$WshShell = New-Object -ComObject WScript.Shell
foreach ($lnkPath in @(
    "$env:Public\Desktop\EverythingVS.lnk",
    "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\EverythingVS.lnk"
)) {
    $sc = $WshShell.CreateShortcut($lnkPath)
    $sc.TargetPath = $ExePath
    $sc.WorkingDirectory = $InstallDir
    $sc.IconLocation = "$ExePath,0"
    $sc.Description = "EverythingVS - Ultra-Fast Instant File Search"
    $sc.Save()
}

# Register in Windows Add/Remove Programs
New-Item -Path $RegKey -Force | Out-Null
Set-ItemProperty -Path $RegKey -Name "DisplayName" -Value "$AppName v$Version"
Set-ItemProperty -Path $RegKey -Name "DisplayVersion" -Value $Version
Set-ItemProperty -Path $RegKey -Name "Publisher" -Value "EverythingVS Open Source"
Set-ItemProperty -Path $RegKey -Name "DisplayIcon" -Value $ExePath
Set-ItemProperty -Path $RegKey -Name "InstallLocation" -Value $InstallDir
Set-ItemProperty -Path $RegKey -Name "UninstallString" -Value "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$InstallDir\uninstall.ps1`" -Uninstall"
Set-ItemProperty -Path $RegKey -Name "NoModify" -Value 1 -Type DWord
Set-ItemProperty -Path $RegKey -Name "NoRepair" -Value 1 -Type DWord

Start-Process $ExePath
Add-Type -AssemblyName PresentationFramework
[System.Windows.MessageBox]::Show("EverythingVS v$Version installed successfully to:`n$InstallDir", "EverythingVS Setup", "OK", "Information") | Out-Null
