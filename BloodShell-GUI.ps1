#Requires -Version 5.1
[CmdletBinding()]
param(
    [ValidateSet("Install", "Update")]
    [string]$Mode = "Install",
    [string]$InstallDir = (Join-Path $HOME "BloodShell"),
    [string]$CurrentVersion = "0.0.0",
    [string]$ManifestUrl = "https://rezal.online/blood-shell/update.json"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$form = New-Object System.Windows.Forms.Form
$form.Text = "Blood Shell"
$form.Size = New-Object System.Drawing.Size(460, 230)
$form.StartPosition = "CenterScreen"
$form.FormBorderStyle = "FixedDialog"
$form.MaximizeBox = $false
$form.MinimizeBox = $false
$form.TopMost = $true
$form.BackColor = [System.Drawing.Color]::FromArgb(18, 24, 24)

$title = New-Object System.Windows.Forms.Label
$title.Text = if ($Mode -eq "Update") { "Memperbarui Blood Shell" } else { "Memasang Blood Shell" }
$title.Font = New-Object System.Drawing.Font("Segoe UI", 16, [System.Drawing.FontStyle]::Bold)
$title.ForeColor = [System.Drawing.Color]::White
$title.Location = New-Object System.Drawing.Point(24, 20)
$title.Size = New-Object System.Drawing.Size(400, 34)
$form.Controls.Add($title)

$status = New-Object System.Windows.Forms.Label
$status.Text = "Menyiapkan..."
$status.Font = New-Object System.Drawing.Font("Segoe UI", 10)
$status.ForeColor = [System.Drawing.Color]::FromArgb(205, 214, 214)
$status.Location = New-Object System.Drawing.Point(24, 66)
$status.Size = New-Object System.Drawing.Size(400, 48)
$form.Controls.Add($status)

$bar = New-Object System.Windows.Forms.ProgressBar
$bar.Location = New-Object System.Drawing.Point(24, 126)
$bar.Size = New-Object System.Drawing.Size(400, 18)
$bar.Style = "Continuous"
$bar.Minimum = 0
$bar.Maximum = 100
$form.Controls.Add($bar)

$closeButton = New-Object System.Windows.Forms.Button
$closeButton.Text = "Tutup"
$closeButton.Location = New-Object System.Drawing.Point(330, 158)
$closeButton.Size = New-Object System.Drawing.Size(94, 32)
$closeButton.Enabled = $false
$closeButton.Add_Click({ $form.Close() })
$form.Controls.Add($closeButton)

function Set-Progress {
    param([string]$Text, [int]$Value)
    $status.Text = $Text
    $bar.Value = [Math]::Max(0, [Math]::Min(100, $Value))
    [System.Windows.Forms.Application]::DoEvents()
}

$script:Done = $false
$script:Failed = $false

$form.Add_Shown({
    if ($script:Done) { return }
    $script:Done = $true
    $tempRoot = $null
    try {
        Set-Progress "Mengecek versi terbaru..." 10
        $manifest = Invoke-RestMethod -Uri $ManifestUrl -Headers @{ "User-Agent" = "BloodShell-GUI" }
        $latest = [string]$manifest.version

        if ($Mode -eq "Update" -and [version]$latest -le [version]$CurrentVersion) {
            Set-Progress "Sudah versi terbaru ($CurrentVersion)." 100
            $exe = Join-Path $InstallDir "blood-shell.exe"
            if (Test-Path $exe) { Start-Process $exe }
            $closeButton.Enabled = $true
            return
        }

        $tempRoot = Join-Path $env:TEMP ("blood-shell-gui-" + [guid]::NewGuid().ToString("N"))
        New-Item -ItemType Directory -Path $tempRoot | Out-Null
        $zipPath = Join-Path $tempRoot "blood-shell.zip"
        $extractDir = Join-Path $tempRoot "extract"

        Set-Progress "Mengunduh Blood Shell $latest..." 30
        Invoke-WebRequest -Uri ([string]$manifest.url) -OutFile $zipPath -Headers @{ "User-Agent" = "BloodShell-GUI" }

        Set-Progress "Memverifikasi SHA-256..." 50
        $actual = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $expected = ([string]$manifest.sha256).ToLowerInvariant()
        if ($actual -ne $expected) { throw "SHA-256 tidak cocok. Proses dibatalkan." }

        Set-Progress "Mengekstrak paket..." 62
        Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force
        $sourceRoot = $extractDir
        if (-not (Test-Path (Join-Path $sourceRoot "blood-shell.exe"))) {
            $nested = Get-ChildItem $extractDir -Directory | Select-Object -First 1
            if ($nested) { $sourceRoot = $nested.FullName }
        }
        if (-not (Test-Path (Join-Path $sourceRoot "blood-shell.exe"))) {
            throw "Paket belum berisi blood-shell.exe."
        }

        if ($Mode -eq "Update") {
            Set-Progress "Menunggu Blood Shell lama berhenti..." 72
            for ($i = 0; $i -lt 30; $i++) {
                if (-not (Get-Process blood-shell -ErrorAction SilentlyContinue)) { break }
                Start-Sleep -Seconds 1
                [System.Windows.Forms.Application]::DoEvents()
            }
            if (Get-Process blood-shell -ErrorAction SilentlyContinue) {
                throw "Blood Shell lama masih berjalan. Tutup dulu, lalu klik Update lagi."
            }

            $backupDir = Join-Path $InstallDir (".backup-" + $CurrentVersion)
            New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
            foreach ($name in @("blood-shell.exe", "blood-shell-watchdog.exe")) {
                $old = Join-Path $InstallDir $name
                if (Test-Path $old) { Copy-Item $old (Join-Path $backupDir $name) -Force }
            }
        }

        Set-Progress "Memasang berkas..." 85
        New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
        Get-ChildItem $sourceRoot -Force | ForEach-Object {
            if ($_.Name -notin @("build-laptop.log", "update.log")) {
                Copy-Item $_.FullName $InstallDir -Recurse -Force
            }
        }

        Set-Progress "Blood Shell $latest terpasang. Menyalakan..." 100
        Start-Process (Join-Path $InstallDir "blood-shell.exe")
        Start-Sleep -Milliseconds 700
        $form.Close()
    }
    catch {
        $script:Failed = $true
        $status.Text = "Gagal: $($_.Exception.Message)"
        $status.ForeColor = [System.Drawing.Color]::FromArgb(255, 170, 170)
        $bar.Value = 0
        $closeButton.Enabled = $true
        try {
            $logDir = if (Test-Path $InstallDir) { $InstallDir } else { $HOME }
            $_ | Out-String | Set-Content (Join-Path $logDir "blood-shell-gui-error.log") -Encoding UTF8
        } catch {}
    }
    finally {
        if ($tempRoot -and (Test-Path $tempRoot)) {
            Remove-Item $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
})

[void]$form.ShowDialog()
if ($script:Failed) { exit 1 }
