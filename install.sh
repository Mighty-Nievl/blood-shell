#!/usr/bin/env bash
set -euo pipefail

BASE_URL="${BLOOD_SHELL_BASE_URL:-https://rezal.online/blood-shell}"
INSTALL_DIR="${BLOOD_SHELL_INSTALL_DIR:-$HOME/BloodShell}"

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ;;
  *)
    echo "Blood Shell saat ini hanya untuk Windows 10/11 x64." >&2
    echo "Jalankan perintah ini dari Git Bash di Windows." >&2
    exit 1
    ;;
esac

command -v curl >/dev/null 2>&1 || { echo "curl tidak ditemukan." >&2; exit 1; }
command -v powershell.exe >/dev/null 2>&1 || { echo "powershell.exe tidak ditemukan." >&2; exit 1; }

tmp_dir="$(mktemp -d)"
trap 'rm -rf "$tmp_dir"' EXIT

echo "Mengunduh manifest Blood Shell..."
curl -fsSL "$BASE_URL/update.json" -o "$tmp_dir/update.json"

read_manifest() {
  powershell.exe -NoProfile -Command \
    "\$m = Get-Content -Raw '$1' | ConvertFrom-Json; \$m.$2" | tr -d '\r'
}

# Git Bash path to Windows path for PowerShell.
win_tmp="$(cygpath -w "$tmp_dir/update.json" 2>/dev/null || echo "$tmp_dir/update.json")"
version="$(read_manifest "$win_tmp" version)"
zip_url="$(read_manifest "$win_tmp" url)"
expected_sha="$(read_manifest "$win_tmp" sha256 | tr '[:upper:]' '[:lower:]')"

echo "Versi: $version"
echo "Mengunduh paket..."
curl -fL "$zip_url" -o "$tmp_dir/blood-shell.zip"

actual_sha="$(sha256sum "$tmp_dir/blood-shell.zip" | awk '{print $1}')"
if [ "$actual_sha" != "$expected_sha" ]; then
  echo "SHA-256 tidak cocok. Instalasi dibatalkan." >&2
  exit 1
fi
echo "SHA-256 cocok."

mkdir -p "$INSTALL_DIR" "$tmp_dir/extract"
powershell.exe -NoProfile -Command \
  "Expand-Archive -Force -Path '$(cygpath -w "$tmp_dir/blood-shell.zip")' -DestinationPath '$(cygpath -w "$tmp_dir/extract")'"

source_dir="$tmp_dir/extract"
if [ ! -f "$source_dir/main.blood" ]; then
  source_dir="$(find "$tmp_dir/extract" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
fi
if [ -z "${source_dir:-}" ] || [ ! -f "$source_dir/main.blood" ]; then
  echo "Paket tidak berisi main.blood." >&2
  exit 1
fi

cp -R "$source_dir"/. "$INSTALL_DIR"/

echo "Membangun Blood Shell di $INSTALL_DIR ..."
(
  cd "$INSTALL_DIR"
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$INSTALL_DIR/BUILD-LAPTOP.ps1")"
)

echo ""
echo "Blood Shell $version terpasang di $INSTALL_DIR"
echo "Menyalakan sebagai aplikasi biasa. Explorer tetap hidup."
"$INSTALL_DIR/blood-shell.exe" >/dev/null 2>&1 &
