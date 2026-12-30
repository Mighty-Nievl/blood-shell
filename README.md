# Blood Shell

Shell desktop Windows yang ditulis memakai bahasa Blood, dengan jembatan
Win32 kecil untuk hal yang memang milik Windows. Tujuannya menggantikan peran
`explorer.exe`: desktop, taskbar, launcher, jendela berkas, tray, hotkey,
status sistem, dan watchdog pemulihan.

> Status 30 Desember 2026: v1 integrasi Win32.
> Kode Blood dan IR Windows sudah terverifikasi dari Linux, tetapi `.exe`
> belum pernah dijalankan di Windows. Uji pertama wajib sebagai aplikasi biasa,
> lalu di VM, sebelum menjadikannya shell login.

## Yang sudah terhubung

- Desktop 1366×768, taskbar, launcher, tema gelap/terang.
- Folder asli dari akun pengguna: Beranda, Dokumen, Unduhan, Gambar, Musik,
  dan Drive C.
- Navigasi folder, tombol Kembali, ukuran berkas, berkas tersembunyi, dan
  batas tampil 500 item agar folder raksasa tidak membekukan antarmuka.
- Membuka berkas dan aplikasi melalui `ShellExecuteW`.
- Daftar jendela Windows asli di taskbar, klik untuk mengaktifkan jendela.
- Jam, tanggal, baterai, status daya, dan status Explorer dari Win32.
- Ikon tray Blood Shell.
- Hotkey global:
  - `Ctrl+Alt+Space`: launcher
  - `Ctrl+Alt+E`: berkas
  - `Ctrl+Alt+Q`: tampilkan launcher untuk keluar
- Heartbeat tiap detik ke `%LOCALAPPDATA%\BloodShell\heartbeat.txt`.
- Watchdog terpisah yang:
  - menyalakan ulang shell bila crash;
  - menghentikan shell bila heartbeat berhenti lebih dari 15 detik sesudah
    masa tenggang awal 20 detik;
  - sesudah 3 kegagalan cepat berturut-turut, memulihkan shell pengguna lama
    dan menyalakan Explorer lagi;
  - menulis log ke `%LOCALAPPDATA%\BloodShell\watchdog.log`.
- Perintah eksplisit untuk membaca, memasang, dan mencopot shell pengguna.
  Pemasangan dan pencopotan wajib memakai `--yes`.

## Arsitektur

- `main.blood`: desktop, taskbar, launcher, berkas, dan keadaan antarmuka.
- `win32.blood`: API Blood yang aman di atas FFI.
- `native/blood_shell_win32.c`: EnumWindows, tray, hotkey, baterai, jam,
  ShellExecute, registry shell pengguna, dan pemulihan Explorer.
- `native/blood_shell_stub.c`: stub Linux/macOS agar tes dan build pratinjau
  tetap jalan tanpa berpura-pura menjadi Windows.
- `watchdog.blood`: proses penjaga dan jalan pulang ke Explorer.

Blood menangani logika dan antarmuka. C hanya menjadi jembatan Win32 yang
sempit, bukan tempat logika produk disembunyikan.

## Membangun di Windows

Kebutuhan:

- Windows 10 atau 11 x86-64.
- Blood 0.0.27 untuk Windows.
- LLVM Clang 16 atau lebih baru dan `lld-link.exe`.
- Visual Studio Build Tools dengan beban kerja desktop C++.
- Windows 10 atau 11 SDK.
- PowerShell 7 disarankan.

Dari folder proyek:

```powershell
blood --version
blood pkg lock
blood test
blood check
blood lint
blood build blood_shell.main -o blood-shell.exe
blood build blood_shell.watchdog.main -o blood-shell-watchdog.exe
.\blood-shell.exe
```

Untuk laptop tanpa AVX2, atur sebelum build:

```powershell
$env:BLOOD_CPU = "x86-64"
```

Uji pertama cukup jalankan `blood-shell.exe` sebagai aplikasi biasa selagi
Explorer masih hidup. Periksa folder asli, daftar jendela taskbar, tray,
hotkey, jam, dan baterai. Jangan pasang sebagai shell pada uji pertama.

## Perintah shell

Baca shell pengguna sekarang:

```powershell
.\blood-shell.exe --current-shell
```

Nyalakan Explorer tanpa mengubah registry:

```powershell
.\blood-shell.exe --restore-explorer
```

Pasang watchdog sebagai shell pengguna. Perintah ini menyimpan shell lama di
`HKCU\Software\BloodShell\PreviousShell`, lalu mengubah
`HKCU\Software\Microsoft\Windows NT\CurrentVersion\Winlogon\Shell`.
Lakukan hanya di VM atau sesudah restore point dan uji watchdog bersih:

```powershell
.\blood-shell.exe --install-shell --yes
```

Copot dan pulihkan shell lama, lalu nyalakan Explorer:

```powershell
.\blood-shell.exe --uninstall-shell --yes
```

## Verifikasi dari Linux

Blood 0.0.27 di Linux x86-64:

- `blood test`: 5 tes lulus.
- `blood check`: lulus.
- `blood lint`: 0 temuan.
- Build Linux shell: berhasil, sekitar 1,4 MB.
- Build Linux watchdog: berhasil, sekitar 447 KB.
- Watchdog diuji dengan proses bersih dan proses gagal:
  - proses bersih keluar kode 0;
  - proses gagal dicoba 3 kali, lalu jalur pemulihan Explorer dipanggil.
- Emit IR Windows x64:
  - shell 77 shard;
  - watchdog 59 shard.
- Link `.exe` dari Linux: belum bisa karena mesin ini tidak mempunyai MSVC
  CRT dan Windows SDK.

## Yang belum selesai

- Belum ada bukti jalan di Windows asli.
- Belum ada ikon aplikasi/jendela asli, menu konteks, drag and drop, Recycle
  Bin, operasi salin/pindah, pencarian berkas, atau pengaturan startup.
- Taskbar baru menampilkan maksimal 5 jendela.
- Desktop belum mengambil alih work area, ikon desktop Windows, wallpaper,
  notifikasi, Alt-Tab, atau system tray aplikasi lain.
- Pencarian launcher belum aktif.
- Ukuran jendela masih tetap 1366×768.

## Arah desain

- Clean, tenang, dan tidak meniru WinRust.
- Satu aksen merah Blood, dipakai secukupnya.
- Border seperlunya, tanpa kartu bertumpuk.
- Sidebar sempit, daftar berkas lega, teks terbaca di 1366×768.
- Thumbnail dan preview mati secara bawaan.
- Animasi hanya untuk perubahan keadaan yang membantu orientasi.
