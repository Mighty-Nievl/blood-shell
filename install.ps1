#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $HOME "BloodShell"),
    [string]$BaseUrl = "https://rezal.online/blood-shell"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

Write-Host "Mengunduh manifest Blood Shell..."
$manifest = Invoke-RestMethod -Uri "$BaseUrl/update.json" -Headers @{ "User-Agent" = "BloodShell-Installer" }
Write-Host "Versi: $($manifest.version)"

$tempRoot = Join-Path $env:TEMP ("blood-shell-install-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $tempRoot | Out-Null
$zipPath = Join-Path $tempRoot "blood-shell.zip"
$extractDir = Join-Path $tempRoot "extract"

try {
    Write-Host "Mengunduh paket..."
    Invoke-WebRequest -Uri ([string]$manifest.url) -OutFile $zipPath -Headers @{ "User-Agent" = "BloodShell-Installer" }

    $actual = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $expected = ([string]$manifest.sha256).ToLowerInvariant()
    if ($actual -ne $expected) { throw "SHA-256 tidak cocok. Instalasi dibatalkan." }
    Write-Host "SHA-256 cocok."

    Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
    $sourceRoot = $extractDir
    if (-not (Test-Path (Join-Path $sourceRoot "main.blood"))) {
        $nested = Get-ChildItem $extractDir -Directory | Select-Object -First 1
        if ($nested) { $sourceRoot = $nested.FullName }
    }
    if (-not (Test-Path (Join-Path $sourceRoot "main.blood"))) {
        throw "Paket tidak berisi main.blood."
    }

    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
    Get-ChildItem $sourceRoot -Force | ForEach-Object {
        Copy-Item $_.FullName $InstallDir -Recurse -Force
    }

    if (-not (Test-Path (Join-Path $InstallDir "blood-shell.exe"))) {
        throw "Paket rilis belum berisi blood-shell.exe. Instalasi dibatalkan."
    }

    Write-Host ""
    Write-Host "Blood Shell $($manifest.version) terpasang di $InstallDir"
    Write-Host "Menyalakan sebagai aplikasi biasa. Explorer tetap hidup."
    Start-Process (Join-Path $InstallDir "blood-shell.exe")
}
finally {
    Remove-Item $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
}
