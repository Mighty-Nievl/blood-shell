#!/usr/bin/env bash
set -euo pipefail
BASE_URL="${BLOOD_SHELL_BASE_URL:-https://rezal.online/blood-shell}"
INSTALL_DIR="${BLOOD_SHELL_INSTALL_DIR:-$HOME/BloodShell}"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ;;
  *) echo "Blood Shell saat ini hanya untuk Windows 10/11 x64. Jalankan dari Git Bash di Windows." >&2; exit 1 ;;
esac
tmp_gui="$(mktemp --suffix=.ps1)"
curl -fsSL "$BASE_URL/BloodShell-GUI.ps1" -o "$tmp_gui"
powershell.exe -NoProfile -WindowStyle Hidden -Command   "Start-Process powershell.exe -WindowStyle Hidden -ArgumentList @('-NoProfile','-WindowStyle','Hidden','-ExecutionPolicy','Bypass','-File','$(cygpath -w "$tmp_gui")','-Mode','Install','-InstallDir','$(cygpath -w "$INSTALL_DIR")','-ManifestUrl','$BASE_URL/update.json')"
echo "Jendela pemasangan Blood Shell dibuka."
