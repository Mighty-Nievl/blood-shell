#Requires -Version 5.1
[CmdletBinding()]
param(
    [switch]$SkipInstall
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"
$ProjectDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $ProjectDir
$LogPath = Join-Path $ProjectDir "build-laptop.log"

function Write-Step {
    param([string]$Text)
    Write-Host ""
    Write-Host "=== $Text ===" -ForegroundColor Cyan
}

function Refresh-Path {
    $machine = [Environment]::GetEnvironmentVariable("Path", "Machine")
    $user = [Environment]::GetEnvironmentVariable("Path", "User")
    $extra = @(
        "$env:ProgramFiles\LLVM\bin",
        "$env:ProgramFiles\Git\cmd",
        "$env:LOCALAPPDATA\Programs\Blood\bin"
    ) -join ";"
    $env:Path = "$extra;$machine;$user"
}

function Invoke-Checked {
    param(
        [string]$FilePath,
        [string[]]$Arguments
    )
    Write-Host "> $FilePath $($Arguments -join ' ')"
    & $FilePath @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Perintah gagal dengan kode $LASTEXITCODE`: $FilePath $($Arguments -join ' ')"
    }
}

Start-Transcript -Path $LogPath -Force | Out-Null
try {
    Write-Step "Cek laptop"
    $os = Get-CimInstance Win32_OperatingSystem
    $freeRamGb = [math]::Round($os.FreePhysicalMemory / 1MB, 2)
    $drive = Get-PSDrive -Name ([IO.Path]::GetPathRoot($ProjectDir).Substring(0, 1))
    $freeDiskGb = [math]::Round($drive.Free / 1GB, 2)
    Write-Host "Windows: $($os.Caption) $($os.OSArchitecture)"
    Write-Host "RAM bebas: $freeRamGb GB"
    Write-Host "Disk bebas: $freeDiskGb GB"
    if ($freeRamGb -lt 0.8) {
        Write-Warning "RAM bebas sangat sempit. Tutup browser dan aplikasi berat dulu, lalu jalankan lagi."
    }
    if ($freeDiskGb -lt 8) {
        throw "Disk bebas kurang dari 8 GB. Visual Studio Build Tools dan SDK butuh ruang besar."
    }

    Refresh-Path

    if (-not $SkipInstall) {
        if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
            throw "winget tidak ditemukan. Pasang App Installer dari Microsoft Store dulu."
        }

        if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
            Write-Step "Pasang Git"
            Invoke-Checked "winget" @(
                "install", "--id", "Git.Git", "-e",
                "--accept-package-agreements", "--accept-source-agreements"
            )
            Refresh-Path
        } else {
            Write-Host "Git sudah ada."
        }

        if (-not (Get-Command clang -ErrorAction SilentlyContinue) -or
            -not (Get-Command lld-link -ErrorAction SilentlyContinue)) {
            Write-Step "Pasang LLVM Clang dan LLD"
            Invoke-Checked "winget" @(
                "install", "--id", "LLVM.LLVM", "-e",
                "--accept-package-agreements", "--accept-source-agreements"
            )
            Refresh-Path
        } else {
            Write-Host "LLVM sudah ada."
        }

        $vsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $hasCpp = $false
        if (Test-Path $vsWhere) {
            $found = & $vsWhere -latest -products * -requires Microsoft.VisualStudio.Workload.VCTools -property installationPath
            if ($LASTEXITCODE -eq 0 -and $found) { $hasCpp = $true }
        }
        if (-not $hasCpp) {
            Write-Step "Pasang Visual Studio Build Tools C++ dan Windows SDK"
            Write-Host "Ini unduhan paling besar. Laptop boleh lambat, jangan ditutup."
            $override = "--quiet --wait --norestart --nocache " +
                "--add Microsoft.VisualStudio.Workload.VCTools " +
                "--add Microsoft.VisualStudio.Component.Windows11SDK.22621 " +
                "--includeRecommended"
            Invoke-Checked "winget" @(
                "install", "--id", "Microsoft.VisualStudio.2022.BuildTools", "-e",
                "--override", $override,
                "--accept-package-agreements", "--accept-source-agreements"
            )
            Refresh-Path
        } else {
            Write-Host "Visual Studio C++ Build Tools sudah ada."
        }

        $bloodExe = "$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe"
        $needBlood = $true
        if (Test-Path $bloodExe) {
            $versionText = & $bloodExe --version
            if ($versionText -match "0\.0\.27") { $needBlood = $false }
        }
        if ($needBlood) {
            Write-Step "Pasang Blood 0.0.27 resmi"
            $installer = Join-Path $env:TEMP "blood-install-0.0.27.ps1"
            Invoke-WebRequest `
                -Uri "https://raw.githubusercontent.com/anomalyco/blood/HEAD/tools/install/install.ps1" `
                -OutFile $installer
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installer -Version 0.0.27
            if ($LASTEXITCODE -ne 0) {
                throw "Installer Blood gagal dengan kode $LASTEXITCODE."
            }
            Refresh-Path
        } else {
            Write-Host "Blood 0.0.27 sudah ada."
        }
    }

    Write-Step "Cek toolchain"
    Invoke-Checked "blood" @("--version")
    Invoke-Checked "git" @("--version")
    Invoke-Checked "clang" @("--version")
    Invoke-Checked "lld-link" @("--version")

    # Mode hemat untuk laptop RAM sempit: satu pekerja, build bergantian.
    $env:BLOOD_JOBS = "1"

    Write-Step "Kunci dependensi"
    Invoke-Checked "blood" @("pkg", "lock")

    Write-Step "Tes"
    Invoke-Checked "blood" @("test")

    Write-Step "Check"
    Invoke-Checked "blood" @("check")

    Write-Step "Lint"
    Invoke-Checked "blood" @("lint")

    Write-Step "Build Blood Shell"
    Invoke-Checked "blood" @("build", "blood_shell.main", "-o", "blood-shell.exe")

    Write-Step "Build watchdog"
    Invoke-Checked "blood" @("build", "blood_shell.watchdog.main", "-o", "blood-shell-watchdog.exe")

    Write-Step "Hasil"
    foreach ($file in @("blood-shell.exe", "blood-shell-watchdog.exe")) {
        $item = Get-Item $file
        $hash = Get-FileHash $file -Algorithm SHA256
        Write-Host "$file  $([math]::Round($item.Length / 1MB, 2)) MB"
        Write-Host "SHA256 $($hash.Hash)"
    }
    Write-Host ""
    Write-Host "Build selesai. Uji pertama sebagai aplikasi biasa, Explorer jangan dimatikan:"
    Write-Host "  .\blood-shell.exe"
    Write-Host "Jangan jalankan --install-shell dulu."
}
catch {
    Write-Host ""
    Write-Host "BUILD GAGAL: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host "Log lengkap: $LogPath"
    throw
}
finally {
    Stop-Transcript | Out-Null
}
