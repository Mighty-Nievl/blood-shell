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

Add-Type -AssemblyName PresentationFramework
Add-Type -AssemblyName PresentationCore
Add-Type -AssemblyName WindowsBase

[xml]$xaml = @"
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="Blood Shell" Width="440" Height="270"
        WindowStartupLocation="CenterScreen" ResizeMode="NoResize"
        WindowStyle="None" AllowsTransparency="True" Background="Transparent"
        ShowInTaskbar="True" Topmost="True">
  <Border CornerRadius="18" Background="#111A19" BorderBrush="#2C3B38" BorderThickness="1" Padding="28">
    <Grid>
      <Grid.RowDefinitions>
        <RowDefinition Height="Auto"/>
        <RowDefinition Height="Auto"/>
        <RowDefinition Height="Auto"/>
        <RowDefinition Height="Auto"/>
        <RowDefinition Height="*"/>
        <RowDefinition Height="Auto"/>
      </Grid.RowDefinitions>

      <StackPanel Grid.Row="0" Orientation="Horizontal">
        <Border Width="42" Height="42" CornerRadius="12" Background="#D63031">
          <TextBlock Text="B" Foreground="White" FontFamily="Segoe UI" FontSize="22"
                     FontWeight="Bold" HorizontalAlignment="Center" VerticalAlignment="Center"/>
        </Border>
        <StackPanel Margin="14,0,0,0" VerticalAlignment="Center">
          <TextBlock x:Name="TitleText" Text="Blood Shell" Foreground="#EEF2F0"
                     FontFamily="Segoe UI" FontSize="20" FontWeight="SemiBold"/>
          <TextBlock x:Name="SubtitleText" Text="Shell Windows yang ringan" Foreground="#8FA39C"
                     FontFamily="Segoe UI" FontSize="12"/>
        </StackPanel>
        <Button x:Name="CloseTopButton" Content="&#x2715;" Width="32" Height="32"
                HorizontalAlignment="Right" VerticalAlignment="Top" Margin="150,0,0,0"
                Background="Transparent" Foreground="#8FA39C" BorderThickness="0"
                FontFamily="Segoe UI" FontSize="13" Cursor="Hand"/>
      </StackPanel>

      <TextBlock x:Name="StatusText" Grid.Row="2" Margin="0,26,0,0" Text="Menyiapkan..."
                 Foreground="#C9D4D0" FontFamily="Segoe UI" FontSize="13" TextWrapping="Wrap"/>

      <Border Grid.Row="3" Margin="0,14,0,0" Height="8" CornerRadius="4" Background="#24312E">
        <Border x:Name="ProgressFill" HorizontalAlignment="Left" Width="0" CornerRadius="4" Background="#D63031"/>
      </Border>

      <Grid Grid.Row="5" Margin="0,18,0,0">
        <TextBlock x:Name="VersionText" Text="" Foreground="#71847E"
                   FontFamily="Segoe UI" FontSize="11" VerticalAlignment="Center"/>
        <Button x:Name="CloseButton" Content="Tutup" Width="92" Height="36"
                HorizontalAlignment="Right" IsEnabled="False" Cursor="Hand"
                Background="#24312E" Foreground="#EEF2F0" BorderBrush="#34443F"
                FontFamily="Segoe UI" FontSize="13"/>
      </Grid>
    </Grid>
  </Border>
</Window>
"@

$reader = New-Object System.Xml.XmlNodeReader $xaml
$window = [Windows.Markup.XamlReader]::Load($reader)
$title = $window.FindName("TitleText")
$subtitle = $window.FindName("SubtitleText")
$status = $window.FindName("StatusText")
$progress = $window.FindName("ProgressFill")
$versionText = $window.FindName("VersionText")
$closeButton = $window.FindName("CloseButton")
$closeTopButton = $window.FindName("CloseTopButton")

$title.Text = if ($Mode -eq "Update") { "Memperbarui Blood Shell" } else { "Memasang Blood Shell" }
$subtitle.Text = if ($Mode -eq "Update") { "Versi sekarang $CurrentVersion" } else { "Shell Windows yang ringan" }
$closeButton.Add_Click({ $window.Close() })
$closeTopButton.Add_Click({ $window.Close() })
$window.Add_MouseLeftButtonDown({ $window.DragMove() })

function Set-Progress {
    param([string]$Text, [double]$Percent)
    $status.Text = $Text
    $progress.Width = 382 * ([Math]::Max(0, [Math]::Min(100, $Percent)) / 100)
    $window.Dispatcher.Invoke([action]{}, [Windows.Threading.DispatcherPriority]::Render)
}

$script:Started = $false
$script:Failed = $false

$window.Add_ContentRendered({
    if ($script:Started) { return }
    $script:Started = $true
    $tempRoot = $null
    try {
        Set-Progress "Mengecek versi terbaru..." 12
        $manifest = Invoke-RestMethod -Uri $ManifestUrl -Headers @{ "User-Agent" = "BloodShell-GUI" }
        $latest = [string]$manifest.version
        $versionText.Text = "Versi $latest"

        if ($Mode -eq "Update" -and [version]$latest -le [version]$CurrentVersion) {
            Set-Progress "Kamu sudah memakai versi terbaru." 100
            $exe = Join-Path $InstallDir "blood-shell.exe"
            if (Test-Path $exe) { Start-Process $exe }
            $closeButton.IsEnabled = $true
            return
        }

        $tempRoot = Join-Path $env:TEMP ("blood-shell-gui-" + [guid]::NewGuid().ToString("N"))
        New-Item -ItemType Directory -Path $tempRoot | Out-Null
        $zipPath = Join-Path $tempRoot "blood-shell.zip"
        $extractDir = Join-Path $tempRoot "extract"

        Set-Progress "Mengunduh Blood Shell $latest..." 34
        Invoke-WebRequest -Uri ([string]$manifest.url) -OutFile $zipPath -Headers @{ "User-Agent" = "BloodShell-GUI" }

        Set-Progress "Memverifikasi paket..." 54
        $actual = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $expected = ([string]$manifest.sha256).ToLowerInvariant()
        if ($actual -ne $expected) { throw "SHA-256 tidak cocok. Proses dibatalkan." }

        Set-Progress "Mengekstrak paket..." 66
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
            Set-Progress "Menunggu Blood Shell lama berhenti..." 76
            for ($i = 0; $i -lt 30; $i++) {
                if (-not (Get-Process blood-shell -ErrorAction SilentlyContinue)) { break }
                Start-Sleep -Seconds 1
                $window.Dispatcher.Invoke([action]{}, [Windows.Threading.DispatcherPriority]::Render)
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

        Set-Progress "Memasang berkas..." 88
        New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
        Get-ChildItem $sourceRoot -Force | ForEach-Object {
            if ($_.Name -notin @("build-laptop.log", "update.log")) {
                Copy-Item $_.FullName $InstallDir -Recurse -Force
            }
        }

        Set-Progress "Selesai. Menyalakan Blood Shell..." 100
        Start-Process (Join-Path $InstallDir "blood-shell.exe")
        Start-Sleep -Milliseconds 800
        $window.Close()
    }
    catch {
        $script:Failed = $true
        $status.Text = "Gagal: $($_.Exception.Message)"
        $status.Foreground = [Windows.Media.Brushes]::LightSalmon
        $progress.Width = 0
        $closeButton.IsEnabled = $true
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

[void]$window.ShowDialog()
if ($script:Failed) { exit 1 }
