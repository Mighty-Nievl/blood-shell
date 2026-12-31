#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#define _WIN32_IE 0x0A00

#include "blood_shell_win32.h"

#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
BOOL WINAPI SetSuspendState(BOOL,BOOL,BOOL);
#include <shlobj.h>
#include <objbase.h>
#include <tlhelp32.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define BS_EVENT_LAUNCHER 1u
#define BS_EVENT_FILES 2u
#define BS_EVENT_QUIT 3u
#define BS_EVENT_TRAY_CLICK 4u
#define BS_EVENT_TRAY_DOUBLE 5u
#define BS_EVENT_TRAY_RIGHT 6u

#define BS_TRAY_MESSAGE (WM_APP + 41)
#define BS_TRAY_ID 1u
#define BS_HOTKEY_LAUNCHER 101
#define BS_HOTKEY_FILES 102
#define BS_HOTKEY_QUIT 103
#define BS_HOTKEY_PRINTSCREEN 104
#define BS_EVENT_CAP 64u
#define BS_MAX_WINDOWS 128u
#define BS_MAX_TITLE 512u

typedef struct BsResult {
    struct BsResult *next;
    uint64_t len;
    uint8_t data[];
} BsResult;

typedef struct BsBuffer {
    char *data;
    size_t len;
    size_t cap;
    bool failed;
} BsBuffer;

static SRWLOCK g_result_lock = SRWLOCK_INIT;
static BsResult *g_results = NULL;

static SRWLOCK g_event_lock = SRWLOCK_INIT;
static uint32_t g_events[BS_EVENT_CAP];
static size_t g_event_head = 0;
static size_t g_event_count = 0;

static HANDLE g_thread = NULL;
static HANDLE g_ready = NULL;
static HWND g_bridge_window = NULL;
static volatile LONG g_bridge_running = 0;
static volatile LONG g_bridge_failed = 0;

static void bs_push_event(uint32_t code) {
    AcquireSRWLockExclusive(&g_event_lock);
    if (g_event_count < BS_EVENT_CAP) {
        size_t at = (g_event_head + g_event_count) % BS_EVENT_CAP;
        g_events[at] = code;
        g_event_count++;
    }
    ReleaseSRWLockExclusive(&g_event_lock);
}

int32_t blood_shell_win32_poll_event(uint32_t *out_code) {
    if (!out_code) return -2;
    *out_code = 0;
    AcquireSRWLockExclusive(&g_event_lock);
    if (g_event_count == 0) {
        ReleaseSRWLockExclusive(&g_event_lock);
        return 0;
    }
    *out_code = g_events[g_event_head];
    g_event_head = (g_event_head + 1) % BS_EVENT_CAP;
    g_event_count--;
    ReleaseSRWLockExclusive(&g_event_lock);
    return 1;
}

static int32_t bs_publish_result(const char *text, size_t len, uint64_t *out_token, uint64_t *out_len) {
    if (!out_token || !out_len || len > (size_t)16 * 1024 * 1024) return -2;
    *out_token = 0;
    *out_len = 0;
    BsResult *result = (BsResult *)malloc(sizeof(BsResult) + len + 1);
    if (!result) return -3;
    result->next = NULL;
    result->len = (uint64_t)len;
    if (len) memcpy(result->data, text, len);
    result->data[len] = 0;
    AcquireSRWLockExclusive(&g_result_lock);
    result->next = g_results;
    g_results = result;
    ReleaseSRWLockExclusive(&g_result_lock);
    *out_token = (uint64_t)(uintptr_t)result;
    *out_len = (uint64_t)len;
    return 0;
}

uint64_t blood_shell_win32_result_copy(uint64_t token, uint8_t *out, uint64_t out_cap) {
    if (!token || !out) return 0;
    AcquireSRWLockShared(&g_result_lock);
    BsResult *result = g_results;
    while (result && (uint64_t)(uintptr_t)result != token) result = result->next;
    if (!result || out_cap < result->len) {
        ReleaseSRWLockShared(&g_result_lock);
        return 0;
    }
    uint64_t len = result->len;
    if (len) memcpy(out, result->data, (size_t)len);
    ReleaseSRWLockShared(&g_result_lock);
    return len;
}

void blood_shell_win32_result_free(uint64_t token) {
    if (!token) return;
    AcquireSRWLockExclusive(&g_result_lock);
    BsResult **link = &g_results;
    while (*link && (uint64_t)(uintptr_t)*link != token) link = &(*link)->next;
    BsResult *result = *link;
    if (result) *link = result->next;
    ReleaseSRWLockExclusive(&g_result_lock);
    free(result);
}

static void bs_buffer_reserve(BsBuffer *buffer, size_t extra) {
    if (buffer->failed) return;
    size_t need = buffer->len + extra + 1;
    if (need <= buffer->cap) return;
    size_t cap = buffer->cap ? buffer->cap : 1024;
    while (cap < need) {
        if (cap > (size_t)8 * 1024 * 1024) {
            buffer->failed = true;
            return;
        }
        cap *= 2;
    }
    char *next = (char *)realloc(buffer->data, cap);
    if (!next) {
        buffer->failed = true;
        return;
    }
    buffer->data = next;
    buffer->cap = cap;
}

static void bs_buffer_append_n(BsBuffer *buffer, const char *text, size_t len) {
    bs_buffer_reserve(buffer, len);
    if (buffer->failed) return;
    memcpy(buffer->data + buffer->len, text, len);
    buffer->len += len;
    buffer->data[buffer->len] = 0;
}

static void bs_buffer_append(BsBuffer *buffer, const char *text) {
    bs_buffer_append_n(buffer, text, strlen(text));
}

static void bs_buffer_append_utf16(BsBuffer *buffer, const wchar_t *text) {
    int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (needed <= 1) return;
    bs_buffer_reserve(buffer, (size_t)needed - 1);
    if (buffer->failed) return;
    size_t start = buffer->len;
    int written = WideCharToMultiByte(
        CP_UTF8, 0, text, -1, buffer->data + buffer->len, needed, NULL, NULL);
    if (written <= 1) {
        buffer->failed = true;
        return;
    }
    buffer->len += (size_t)written - 1;
    for (size_t i = start; i < buffer->len; i++) {
        if (buffer->data[i] == '\t' || buffer->data[i] == '\r' || buffer->data[i] == '\n') {
            buffer->data[i] = ' ';
        }
    }
    buffer->data[buffer->len] = 0;
}

static wchar_t *bs_utf8_bs_utf8_to_wide(const uint8_t *text, uint64_t len) {
    if (!text || len == 0 || len > 1024 * 1024) return NULL;
    if (memchr(text, 0, (size_t)len)) return NULL;
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)text, (int)len, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc(((size_t)needed + 1) * sizeof(wchar_t));
    if (!wide) return NULL;
    int written = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)text, (int)len, wide, needed);
    if (written != needed) {
        free(wide);
        return NULL;
    }
    wide[needed] = 0;
    return wide;
}

typedef struct BsWindowScan {
    BsBuffer out;
    HWND foreground;
    size_t count;
} BsWindowScan;

static BOOL CALLBACK bs_enum_window(HWND hwnd, LPARAM param) {
    BsWindowScan *scan = (BsWindowScan *)param;
    if (scan->count >= BS_MAX_WINDOWS) return FALSE;
    if (!IsWindowVisible(hwnd) || hwnd == g_bridge_window) return TRUE;
    LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex_style & WS_EX_TOOLWINDOW) return TRUE;
    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner && !(ex_style & WS_EX_APPWINDOW)) return TRUE;

    wchar_t title[BS_MAX_TITLE];
    int title_len = GetWindowTextW(hwnd, title, (int)(sizeof(title) / sizeof(title[0])));
    if (title_len <= 0) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }
    unsigned flags = 0;
    if (hwnd == scan->foreground) flags |= 1u;
    if (IsIconic(hwnd)) flags |= 2u;

    char head[96];
    int head_len = snprintf(
        head, sizeof(head), "%llu\t%lu\t%u\t",
        (unsigned long long)(uintptr_t)hwnd, (unsigned long)pid, flags);
    if (head_len <= 0) return TRUE;
    bs_buffer_append_n(&scan->out, head, (size_t)head_len);
    bs_buffer_append_utf16(&scan->out, title);
    bs_buffer_append(&scan->out, "\n");
    scan->count++;
    return scan->out.failed ? FALSE : TRUE;
}

int32_t blood_shell_win32_windows_snapshot(uint64_t *out_token, uint64_t *out_len) {
    BsWindowScan scan = {0};
    scan.foreground = GetForegroundWindow();
    if (!EnumWindows(bs_enum_window, (LPARAM)&scan) && scan.out.failed) {
        free(scan.out.data);
        return -3;
    }
    int32_t rc = bs_publish_result(scan.out.data ? scan.out.data : "", scan.out.len, out_token, out_len);
    free(scan.out.data);
    return rc;
}

int32_t blood_shell_win32_explorer_running(void) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -3;
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    int32_t found = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"explorer.exe") == 0) {
                found = 1;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

int32_t blood_shell_win32_status_snapshot(uint64_t *out_token, uint64_t *out_len) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    SYSTEM_POWER_STATUS power;
    bool have_power = GetSystemPowerStatus(&power) != 0;
    int battery = have_power && power.BatteryLifePercent != 255 ? power.BatteryLifePercent : -1;
    int ac = have_power ? (power.ACLineStatus == 1 ? 1 : 0) : -1;
    RECT work = {0};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    char text[512];
    int len = snprintf(
        text, sizeof(text),
        "time=%02u.%02u\ndate=%04u-%02u-%02u\nbattery=%d\nac=%d\nscreen=%d,%d\nwork=%ld,%ld,%ld,%ld\nexplorer=%d\n",
        now.wHour, now.wMinute, now.wYear, now.wMonth, now.wDay,
        battery, ac, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
        work.left, work.top, work.right, work.bottom,
        blood_shell_win32_explorer_running());
    if (len <= 0) return -3;
    if ((size_t)len >= sizeof(text)) len = (int)sizeof(text) - 1;
    return bs_publish_result(text, (size_t)len, out_token, out_len);
}

int32_t blood_shell_win32_activate_window(uint64_t raw_hwnd) {
    HWND hwnd = (HWND)(uintptr_t)raw_hwnd;
    if (!hwnd || !IsWindow(hwnd)) return -2;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else ShowWindow(hwnd, SW_SHOW);
    BringWindowToTop(hwnd);
    return SetForegroundWindow(hwnd) ? 0 : -3;
}

int32_t blood_shell_win32_close_window(uint64_t raw_hwnd) {
    HWND hwnd = (HWND)(uintptr_t)raw_hwnd;
    if (!hwnd || !IsWindow(hwnd)) return -2;
    return PostMessageW(hwnd, WM_CLOSE, 0, 0) ? 0 : -3;
}

int32_t blood_shell_win32_open_path(const uint8_t *path, uint64_t path_len) {
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    HINSTANCE result = ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
    free(wide);
    return (INT_PTR)result > 32 ? 0 : -3;
}

int32_t blood_shell_win32_launch_update(void) {
    wchar_t exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return -3;
    wchar_t *slash = wcsrchr(exe_path, L'\\');
    if (!slash) return -3;
    *slash = 0;
    wchar_t script[MAX_PATH];
    wchar_t args[4096];
    if (_snwprintf(script, MAX_PATH, L"%s\\BloodShell-GUI.ps1", exe_path) < 0) return -3;
    if (GetFileAttributesW(script) == INVALID_FILE_ATTRIBUTES) return -4;
    if (_snwprintf(
            args, sizeof(args) / sizeof(args[0]),
            L"-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File \"%s\" -Mode Update -InstallDir \"%s\" -CurrentVersion \"0.5.0\"",
            script, exe_path) < 0) return -3;
    HINSTANCE result = ShellExecuteW(NULL, L"open", L"powershell.exe", args, exe_path, SW_HIDE);
    return (INT_PTR)result > 32 ? 0 : -3;
}

int32_t blood_shell_win32_start_explorer(void) {
    if (blood_shell_win32_explorer_running() == 1) return 0;
    HINSTANCE result = ShellExecuteW(NULL, L"open", L"explorer.exe", NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)result > 32 ? 0 : -3;
}

static bool bs_reg_read_string(HKEY key, const wchar_t *name, wchar_t *out, DWORD out_chars) {
    DWORD type = 0;
    DWORD bytes = out_chars * sizeof(wchar_t);
    LONG rc = RegGetValueW(key, NULL, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, out, &bytes);
    if (rc != ERROR_SUCCESS) return false;
    out[out_chars - 1] = 0;
    return true;
}

static bool bs_reg_write_string(HKEY key, const wchar_t *name, const wchar_t *value) {
    DWORD bytes = (DWORD)((wcslen(value) + 1) * sizeof(wchar_t));
    return RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, bytes) == ERROR_SUCCESS;
}

int32_t blood_shell_win32_shell_registry(
    uint32_t action,
    const uint8_t *path,
    uint64_t path_len,
    uint64_t *out_token,
    uint64_t *out_len
) {
    if (!out_token || !out_len) return -2;
    *out_token = 0;
    *out_len = 0;
    HKEY winlogon = NULL;
    HKEY backup = NULL;
    LONG rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
        0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &winlogon, NULL);
    if (rc != ERROR_SUCCESS) return -3;
    rc = RegCreateKeyExW(
        HKEY_CURRENT_USER, L"Software\\BloodShell",
        0, NULL, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &backup, NULL);
    if (rc != ERROR_SUCCESS) {
        RegCloseKey(winlogon);
        return -3;
    }

    wchar_t current[4096] = L"explorer.exe";
    bs_reg_read_string(winlogon, L"Shell", current, (DWORD)(sizeof(current) / sizeof(current[0])));
    int32_t result = -3;
    wchar_t answer[4096];
    answer[0] = 0;

    if (action == 0) {
        wcsncpy(answer, current, sizeof(answer) / sizeof(answer[0]) - 1);
        result = 0;
    } else if (action == 1) {
        wchar_t *wide_path = bs_utf8_bs_utf8_to_wide(path, path_len);
        if (!wide_path) {
            result = -2;
        } else {
            wchar_t previous[4096];
            if (!bs_reg_read_string(backup, L"PreviousShell", previous, (DWORD)(sizeof(previous) / sizeof(previous[0])))) {
                bs_reg_write_string(backup, L"PreviousShell", current);
            }
            wchar_t command[4096];
            if (wide_path[0] == L'"') {
                wcsncpy(command, wide_path, sizeof(command) / sizeof(command[0]) - 1);
                command[sizeof(command) / sizeof(command[0]) - 1] = 0;
            } else {
                _snwprintf(command, sizeof(command) / sizeof(command[0]), L"\"%s\"", wide_path);
                command[sizeof(command) / sizeof(command[0]) - 1] = 0;
            }
            if (bs_reg_write_string(winlogon, L"Shell", command)) {
                wcsncpy(answer, command, sizeof(answer) / sizeof(answer[0]) - 1);
                result = 0;
            }
            free(wide_path);
        }
    } else if (action == 2) {
        wchar_t previous[4096] = L"explorer.exe";
        bs_reg_read_string(backup, L"PreviousShell", previous, (DWORD)(sizeof(previous) / sizeof(previous[0])));
        if (bs_reg_write_string(winlogon, L"Shell", previous)) {
            RegDeleteValueW(backup, L"PreviousShell");
            wcsncpy(answer, previous, sizeof(answer) / sizeof(answer[0]) - 1);
            result = 0;
        }
    } else {
        result = -2;
    }

    RegCloseKey(backup);
    RegCloseKey(winlogon);
    if (result != 0) return result;
    BsBuffer out = {0};
    bs_buffer_append_utf16(&out, answer);
    result = out.failed ? -3 : bs_publish_result(out.data ? out.data : "", out.len, out_token, out_len);
    free(out.data);
    return result;
}


static uint32_t bs_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xffffffffu;
}
static void bs_put_u32(FILE *f, uint32_t v) {
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    fwrite(b, 1, 4, f);
}
static void bs_png_chunk(FILE *f, const char *type, const uint8_t *data, size_t len) {
    bs_put_u32(f, (uint32_t)len);
    fwrite(type, 1, 4, f);
    if (len) fwrite(data, 1, len, f);
    uint8_t *crc_data = (uint8_t *)malloc(len + 4);
    if (!crc_data) return;
    memcpy(crc_data, type, 4);
    if (len) memcpy(crc_data + 4, data, len);
    bs_put_u32(f, bs_crc32(crc_data, len + 4));
    free(crc_data);
}
static bool bs_write_icon_png(HICON icon, const wchar_t *out_path) {
    const int size = 48;
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bitmap || !bits) { DeleteDC(dc); ReleaseDC(NULL, screen); return false; }
    HGDIOBJ old = SelectObject(dc, bitmap);
    memset(bits, 0, (size_t)size * size * 4);
    DrawIconEx(dc, 0, 0, icon, size, size, 0, NULL, DI_NORMAL);
    size_t raw_len = (size_t)size * (1 + size * 4);
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) { SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); ReleaseDC(NULL, screen); return false; }
    uint8_t *src = (uint8_t *)bits;
    for (int y = 0; y < size; y++) {
        uint8_t *row = raw + (size_t)y * (1 + size * 4);
        row[0] = 0;
        for (int x = 0; x < size; x++) {
            uint8_t *px = src + ((size_t)y * size + x) * 4;
            uint8_t *out = row + 1 + x * 4;
            out[0] = px[2]; out[1] = px[1]; out[2] = px[0];
            out[3] = px[3] ? px[3] : ((px[0] || px[1] || px[2]) ? 255 : 0);
        }
    }
    FILE *f = _wfopen(out_path, L"wb");
    if (!f) { free(raw); SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); ReleaseDC(NULL, screen); return false; }
    static const uint8_t sig[8] = {137,80,78,71,13,10,26,10};
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13] = {0,0,0,48,0,0,0,48,8,6,0,0,0};
    bs_png_chunk(f, "IHDR", ihdr, sizeof(ihdr));
    size_t zcap = raw_len + 64;
    uint8_t *z = (uint8_t *)malloc(zcap);
    size_t zlen = 0;
    if (z) {
        z[zlen++] = 0x78; z[zlen++] = 0x01;
        size_t offset = 0;
        while (offset < raw_len) {
            size_t block = raw_len - offset > 65535 ? 65535 : raw_len - offset;
            z[zlen++] = offset + block >= raw_len ? 1 : 0;
            z[zlen++] = (uint8_t)block; z[zlen++] = (uint8_t)(block >> 8);
            uint16_t nblock = (uint16_t)~(uint16_t)block;
            z[zlen++] = (uint8_t)nblock; z[zlen++] = (uint8_t)(nblock >> 8);
            memcpy(z + zlen, raw + offset, block); zlen += block; offset += block;
        }
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < raw_len; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
        uint32_t adler = (b << 16) | a;
        z[zlen++] = (uint8_t)(adler >> 24); z[zlen++] = (uint8_t)(adler >> 16);
        z[zlen++] = (uint8_t)(adler >> 8); z[zlen++] = (uint8_t)adler;
        bs_png_chunk(f, "IDAT", z, zlen);
        free(z);
    }
    bs_png_chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); ReleaseDC(NULL, screen);
    return true;
}
static bool bs_extract_icon_png(const wchar_t *source, wchar_t *out, size_t out_chars) {
    wchar_t local[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%s\\BloodShell\\icons", local);
    CreateDirectoryW(local, NULL);
    wchar_t parent[MAX_PATH];
    _snwprintf(parent, MAX_PATH, L"%s\\BloodShell", local);
    CreateDirectoryW(parent, NULL);
    CreateDirectoryW(dir, NULL);
    uint32_t hash = 2166136261u;
    for (const wchar_t *p = source; *p; p++) { hash ^= (uint32_t)*p; hash *= 16777619u; }
    _snwprintf(out, out_chars, L"%s\\%08x.png", dir, hash);
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return true;
    SHFILEINFOW info = {0};
    DWORD_PTR ok = SHGetFileInfoW(source, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON);
    if (!ok || !info.hIcon) return false;
    bool written = bs_write_icon_png(info.hIcon, out);
    DestroyIcon(info.hIcon);
    return written;
}

int32_t blood_shell_win32_resolve_icon(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    if (!out_token || !out_len) return -2;
    *out_token = 0;
    *out_len = 0;
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    wchar_t answer[MAX_PATH * 2];
    wcsncpy(answer, wide, sizeof(answer) / sizeof(answer[0]) - 1);
    answer[sizeof(answer) / sizeof(answer[0]) - 1] = 0;
    size_t len = wcslen(wide);
    if (len > 4 && _wcsicmp(wide + len - 4, L".lnk") == 0) {
        HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        IShellLinkW *link = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                &IID_IShellLinkW, (void **)&link)) && link) {
            IPersistFile *file = NULL;
            if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file) {
                if (SUCCEEDED(file->lpVtbl->Load(file, wide, STGM_READ))) {
                    wchar_t icon[MAX_PATH * 2] = {0};
                    int index = 0;
                    if (SUCCEEDED(link->lpVtbl->GetIconLocation(link, icon,
                            (int)(sizeof(icon) / sizeof(icon[0])), &index)) && icon[0]) {
                        ExpandEnvironmentStringsW(icon, answer,
                            (DWORD)(sizeof(answer) / sizeof(answer[0])));
                    } else {
                        wchar_t target[MAX_PATH * 2] = {0};
                        WIN32_FIND_DATAW found = {0};
                        if (SUCCEEDED(link->lpVtbl->GetPath(link, target,
                                (int)(sizeof(target) / sizeof(target[0])), &found, 0)) && target[0]) {
                            wcsncpy(answer, target, sizeof(answer) / sizeof(answer[0]) - 1);
                            answer[sizeof(answer) / sizeof(answer[0]) - 1] = 0;
                        }
                    }
                }
                file->lpVtbl->Release(file);
            }
            link->lpVtbl->Release(link);
        }
        if (init == S_OK || init == S_FALSE) CoUninitialize();
    }
    free(wide);
    BsBuffer out = {0};
    bs_buffer_append_utf16(&out, answer);
    int32_t result = out.failed ? -3 : bs_publish_result(out.data ? out.data : "", out.len, out_token, out_len);
    free(out.data);
    return result;
}


int32_t blood_shell_win32_icon_rgba(
    const uint8_t *path, uint64_t path_len, uint8_t *out, uint64_t out_cap
) {
    if (!out || out_cap < 48u * 48u * 4u) return -2;
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    SHFILEINFOW info = {0};
    DWORD_PTR ok = SHGetFileInfoW(wide, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON);
    free(wide);
    if (!ok || !info.hIcon) return -3;
    const int size = 48;
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bitmap || !bits) {
        DestroyIcon(info.hIcon); DeleteDC(dc); ReleaseDC(NULL, screen); return -3;
    }
    HGDIOBJ old = SelectObject(dc, bitmap);
    memset(bits, 0, (size_t)size * size * 4);
    DrawIconEx(dc, 0, 0, info.hIcon, size, size, 0, NULL, DI_NORMAL);
    uint8_t *src = (uint8_t *)bits;
    for (int i = 0; i < size * size; i++) {
        uint8_t *px = src + i * 4;
        uint8_t *dst = out + i * 4;
        dst[0] = px[2]; dst[1] = px[1]; dst[2] = px[0];
        dst[3] = px[3] ? px[3] : ((px[0] || px[1] || px[2]) ? 255 : 0);
    }
    SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc); ReleaseDC(NULL, screen);
    DestroyIcon(info.hIcon);
    return 0;
}

static LRESULT CALLBACK bs_bridge_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_HOTKEY) {
        if (wparam == BS_HOTKEY_LAUNCHER) bs_push_event(BS_EVENT_LAUNCHER);
        else if (wparam == BS_HOTKEY_FILES) bs_push_event(BS_EVENT_FILES);
        else if (wparam == BS_HOTKEY_QUIT) bs_push_event(BS_EVENT_QUIT);
        else if (wparam == BS_HOTKEY_PRINTSCREEN) {
            ShellExecuteW(NULL, L"open", L"ms-screenclip:", NULL, NULL, SW_SHOWNORMAL);
        }
        return 0;
    }
    if (message == BS_TRAY_MESSAGE) {
        UINT event = LOWORD(lparam);
        if (event == WM_LBUTTONUP) bs_push_event(BS_EVENT_TRAY_CLICK);
        else if (event == WM_LBUTTONDBLCLK) bs_push_event(BS_EVENT_TRAY_DOUBLE);
        else if (event == WM_RBUTTONUP) bs_push_event(BS_EVENT_TRAY_RIGHT);
        return 0;
    }
    if (message == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static DWORD WINAPI bs_bridge_thread(void *unused) {
    (void)unused;
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW window_class = {0};
    window_class.lpfnWndProc = bs_bridge_proc;
    window_class.hInstance = instance;
    window_class.lpszClassName = L"BloodShellBridge";
    RegisterClassW(&window_class);

    g_bridge_window = CreateWindowExW(
        WS_EX_TOOLWINDOW, window_class.lpszClassName, L"Blood Shell",
        WS_POPUP, 0, 0, 1, 1, NULL, NULL, instance, NULL);
    if (!g_bridge_window) {
        InterlockedExchange(&g_bridge_failed, 1);
        if (g_ready) SetEvent(g_ready);
        return 1;
    }

    RegisterHotKey(g_bridge_window, BS_HOTKEY_LAUNCHER, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE);
    RegisterHotKey(g_bridge_window, BS_HOTKEY_FILES, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'E');
    RegisterHotKey(g_bridge_window, BS_HOTKEY_QUIT, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'Q');
    RegisterHotKey(g_bridge_window, BS_HOTKEY_PRINTSCREEN, MOD_NOREPEAT, VK_SNAPSHOT);

    NOTIFYICONDATAW tray = {0};
    tray.cbSize = sizeof(tray);
    tray.hWnd = g_bridge_window;
    tray.uID = BS_TRAY_ID;
    tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray.uCallbackMessage = BS_TRAY_MESSAGE;
    tray.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wcsncpy(tray.szTip, L"Blood Shell", sizeof(tray.szTip) / sizeof(tray.szTip[0]) - 1);
    Shell_NotifyIconW(NIM_ADD, &tray);
    tray.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &tray);

    InterlockedExchange(&g_bridge_running, 1);
    if (g_ready) SetEvent(g_ready);

    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    Shell_NotifyIconW(NIM_DELETE, &tray);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_LAUNCHER);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_FILES);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_QUIT);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_PRINTSCREEN);
    g_bridge_window = NULL;
    InterlockedExchange(&g_bridge_running, 0);
    return 0;
}

int32_t blood_shell_win32_start(void) {
    if (InterlockedCompareExchange(&g_bridge_running, 0, 0) == 1) return 0;
    if (g_thread) {
        WaitForSingleObject(g_thread, 0);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    InterlockedExchange(&g_bridge_failed, 0);
    g_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_ready) return -3;
    g_thread = CreateThread(NULL, 0, bs_bridge_thread, NULL, 0, NULL);
    if (!g_thread) {
        CloseHandle(g_ready);
        g_ready = NULL;
        return -3;
    }
    WaitForSingleObject(g_ready, 2000);
    CloseHandle(g_ready);
    g_ready = NULL;
    return InterlockedCompareExchange(&g_bridge_failed, 0, 0) == 1 ? -3 : 0;
}

int32_t blood_shell_win32_stop(void) {
    if (g_bridge_window) PostMessageW(g_bridge_window, WM_CLOSE, 0, 0);
    if (g_thread) {
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    return 0;
}

int blood_shell_win32_action(uint32_t code,const uint8_t*path,uint64_t plen,const uint8_t*dest,uint64_t dlen){
 wchar_t *p=bs_utf8_bs_utf8_to_wide(path,plen),*d=bs_utf8_bs_utf8_to_wide(dest,dlen); int rc=-1; if(!p||!d){free(p);free(d);return -1;}
 if(code==1){ if(OpenClipboard(NULL)){EmptyClipboard(); size_t n=(wcslen(p)+1)*sizeof(wchar_t); HGLOBAL h=GlobalAlloc(GMEM_MOVEABLE,n); if(h){void*m=GlobalLock(h);memcpy(m,p,n);GlobalUnlock(h);rc=SetClipboardData(CF_UNICODETEXT,h)?0:-1;} CloseClipboard();} }
 else if(code==2){ wchar_t from[MAX_PATH+2]={0}; wcsncpy(from,p,MAX_PATH); SHFILEOPSTRUCTW op={0};op.wFunc=FO_DELETE;op.pFrom=from;op.fFlags=FOF_ALLOWUNDO|FOF_NOCONFIRMATION;rc=SHFileOperationW(&op)==0?0:-1; }
 else if(code==3){ SHELLEXECUTEINFOW ei={0};ei.cbSize=sizeof(ei);ei.lpVerb=L"properties";ei.lpFile=p;ei.nShow=SW_SHOW;ei.fMask=SEE_MASK_INVOKEIDLIST;rc=ShellExecuteExW(&ei)?0:-1; }
 else if(code==4){ wchar_t full[MAX_PATH];_snwprintf(full,MAX_PATH,L"%s\\Folder Baru",p);rc=CreateDirectoryW(full,NULL)?0:-1; }
 else if(code==5||code==6){ wchar_t from[MAX_PATH+2]={0},to[MAX_PATH+2]={0};wcsncpy(from,p,MAX_PATH);wcsncpy(to,d,MAX_PATH);SHFILEOPSTRUCTW op={0};op.wFunc=code==5?FO_COPY:FO_MOVE;op.pFrom=from;op.pTo=to;op.fFlags=FOF_NOCONFIRMATION|FOF_RENAMEONCOLLISION;rc=SHFileOperationW(&op)==0?0:-1; }
 else if(code==7){ rc=MoveFileW(p,d)?0:-1; }
 else if(code==8){ rc=LockWorkStation()?0:-1; }
 else if(code==9){ rc=SetSuspendState(FALSE,FALSE,FALSE)?0:-1; }
 else if(code>=10&&code<=12){ HANDLE tok;TOKEN_PRIVILEGES tp;if(OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,&tok)){LookupPrivilegeValueW(NULL,SE_SHUTDOWN_NAME,&tp.Privileges[0].Luid);tp.PrivilegeCount=1;tp.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;AdjustTokenPrivileges(tok,FALSE,&tp,0,NULL,NULL);CloseHandle(tok);} UINT f=code==10?EWX_REBOOT:code==11?EWX_SHUTDOWN:EWX_LOGOFF;rc=ExitWindowsEx(f|EWX_FORCEIFHUNG,SHTDN_REASON_MAJOR_OTHER)?0:-1; }
 else if(code>=13&&code<=16){ HWND h=(HWND)(uintptr_t)wcstoull(p,NULL,10); RECT wa;SystemParametersInfoW(SPI_GETWORKAREA,0,&wa,0);int w=wa.right-wa.left,hh=wa.bottom-wa.top; if(code==13)rc=SetWindowPos(h,NULL,wa.left,wa.top,w/2,hh,SWP_NOZORDER)?0:-1; else if(code==14)rc=SetWindowPos(h,NULL,wa.left+w/2,wa.top,w/2,hh,SWP_NOZORDER)?0:-1; else if(code==15)rc=ShowWindow(h,SW_MAXIMIZE)?0:-1; else rc=ShowWindow(h,SW_MINIMIZE)?0:-1; }
 else if(code==30){ HWND h=FindWindowW(NULL,L"Blood Shell"); if(h){ typedef struct{int state;int flags;DWORD color;int anim;} ACCENT; typedef struct{int attr;void*data;size_t size;} COMP; ACCENT a={4,2,0xCC202020,0}; COMP c={19,&a,sizeof(a)}; HMODULE u=GetModuleHandleW(L"user32.dll"); typedef BOOL(WINAPI*Fn)(HWND,COMP*); Fn fn=(Fn)GetProcAddress(u,"SetWindowCompositionAttribute"); if(fn)rc=fn(h,&c)?0:-1; } }
 free(p);free(d);return rc;
}
