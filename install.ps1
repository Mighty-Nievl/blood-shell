#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $HOME "BloodShell"),
    [string]$BaseUrl = "https://rezal.online/blood-shell"
)
Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"
$guiPath = Join-Path $env:TEMP "BloodShell-GUI.ps1"
Invoke-WebRequest -Uri "$BaseUrl/BloodShell-GUI.ps1" -OutFile $guiPath -Headers @{ "User-Agent" = "BloodShell-Installer" }
Start-Process powershell.exe -WindowStyle Hidden -ArgumentList @(
    "-NoProfile", "-WindowStyle", "Hidden", "-ExecutionPolicy", "Bypass",
    "-File", $guiPath, "-Mode", "Install", "-InstallDir", $InstallDir,
    "-ManifestUrl", "$BaseUrl/update.json"
)
Write-Host "Jendela pemasangan Blood Shell dibuka."
