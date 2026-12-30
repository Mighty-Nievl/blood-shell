#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$InstallDir = (Split-Path -Parent $MyInvocation.MyCommand.Path),
    [string]$ManifestUrl = "https://rezal.online/blood-shell/update.json"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"
$CurrentVersion = "0.3.4"
$LogPath = Join-Path $InstallDir "update.log"
$GuiScript = Join-Path $InstallDir "BloodShell-GUI.ps1"
if (Test-Path $GuiScript) {
    Start-Process powershell.exe -WindowStyle Hidden -ArgumentList @(
        "-NoProfile", "-WindowStyle", "Hidden", "-ExecutionPolicy", "Bypass",
        "-File", $GuiScript, "-Mode", "Update", "-InstallDir", $InstallDir,
        "-CurrentVersion", $CurrentVersion, "-ManifestUrl", $ManifestUrl
    )
    return
}

function Write-Step {
    param([string]$Text)
    Write-Host ""
    Write-Host "=== $Text ===" -ForegroundColor Cyan
}

Start-Transcript -Path $LogPath -Force | Out-Null
try {
    Write-Host "Blood Shell updater"
    Write-Host "Versi sekarang: $CurrentVersion"
    Write-Host "Folder: $InstallDir"

    Write-Step "Cek versi terbaru"
    $manifest = Invoke-RestMethod -Uri $ManifestUrl -Headers @{ "User-Agent" = "BloodShell-Updater" }
    $latest = [string]$manifest.version
    Write-Host "Versi terbaru: $latest"
    if ([version]$latest -le [version]$CurrentVersion) {
        Write-Host "Sudah versi terbaru."
        $exe = Join-Path $InstallDir "blood-shell.exe"
        if (Test-Path $exe) { Start-Process $exe }
        return
    }

    $tempRoot = Join-Path $env:TEMP ("blood-shell-update-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $tempRoot | Out-Null
    $zipPath = Join-Path $tempRoot "blood-shell.zip"
    $extractDir = Join-Path $tempRoot "extract"

    Write-Step "Unduh Blood Shell $latest"
    Invoke-WebRequest -Uri ([string]$manifest.url) -OutFile $zipPath -Headers @{ "User-Agent" = "BloodShell-Updater" }

    Write-Step "Verifikasi SHA-256"
    $actual = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $expected = ([string]$manifest.sha256).ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "SHA-256 tidak cocok. Update dibatalkan."
    }
    Write-Host "SHA-256 cocok."

    Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
    $sourceRoot = $extractDir
    $nested = Get-ChildItem $extractDir -Directory | Select-Object -First 1
    if ($nested -and -not (Test-Path (Join-Path $extractDir "main.blood"))) {
        $sourceRoot = $nested.FullName
    }
    if (-not (Test-Path (Join-Path $sourceRoot "main.blood"))) {
        throw "Paket update tidak berisi main.blood."
    }

    Write-Step "Tunggu Blood Shell lama berhenti"
    for ($i = 0; $i -lt 30; $i++) {
        if (-not (Get-Process blood-shell -ErrorAction SilentlyContinue)) { break }
        Start-Sleep -Seconds 1
    }
    if (Get-Process blood-shell -ErrorAction SilentlyContinue) {
        throw "Blood Shell lama masih berjalan. Tutup dulu, lalu klik Update lagi."
    }

    Write-Step "Cadangkan versi lama"
    $backupDir = Join-Path $InstallDir (".backup-" + $CurrentVersion)
    New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
    foreach ($name in @("blood-shell.exe", "blood-shell-watchdog.exe")) {
        $old = Join-Path $InstallDir $name
        if (Test-Path $old) { Copy-Item $old (Join-Path $backupDir $name) -Force }
    }

    Write-Step "Pasang berkas baru"
    Get-ChildItem $sourceRoot -Force | ForEach-Object {
        if ($_.Name -notin @("build-laptop.log", "update.log")) {
            Copy-Item $_.FullName $InstallDir -Recurse -Force
        }
    }

    if (Test-Path (Join-Path $sourceRoot "blood-shell.exe")) {
        Write-Host "Paket sudah berisi .exe, build dilewati."
    } else {
        Write-Step "Build versi baru"
        Push-Location $InstallDir
        try {
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $InstallDir "BUILD-LAPTOP.ps1")
            if ($LASTEXITCODE -ne 0) { throw "Build update gagal dengan kode $LASTEXITCODE." }
        }
        finally {
            Pop-Location
        }
    }

    Write-Step "Selesai"
    Write-Host "Blood Shell $latest terpasang. Menyalakan lagi..."
    Start-Process (Join-Path $InstallDir "blood-shell.exe")
}
catch {
    Write-Host ""
    Write-Host "UPDATE GAGAL: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host "Log: $LogPath"
    Write-Host "Versi lama tidak dihapus. Tekan Enter untuk menutup."
    Read-Host | Out-Null
    throw
}
finally {
    Stop-Transcript | Out-Null
}
