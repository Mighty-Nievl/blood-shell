#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#define _WIN32_IE 0x0A00

#include "blood_shell_win32.h"

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <dwmapi.h>
BOOL WINAPI SetSuspendState(BOOL,BOOL,BOOL);
#include <shlobj.h>
#include <objbase.h>
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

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

#define BS_EVENT_WIN_KEY 7u
#define BS_EVENT_WIN_E 8u
#define BS_EVENT_WIN_D 9u

#define BS_ROLE_DESKTOP 1u
#define BS_ROLE_TASKBAR 2u
#define BS_ROLE_FLYOUT 3u
#define BS_ROLE_EXPLORER 4u
#define BS_TASKBAR_DIP 48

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
static HHOOK g_key_hook = NULL;
static bool g_win_down = false;
static bool g_win_used = false;
static RECT g_saved_work = {0};
static bool g_work_changed = false;

/* GUID lokal supaya tidak bergantung pada INITGUID. */
static const GUID BS_CLSID_MMDeviceEnumerator = {0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const GUID BS_IID_IMMDeviceEnumerator = {0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
static const GUID BS_IID_IAudioEndpointVolume = {0x5CDF2C82,0x841E,0x4546,{0x97,0x22,0x0C,0xF7,0x40,0x78,0x22,0x9A}};
static const GUID BS_IID_IShellItemImageFactory = {0xbcc18b79,0xba16,0x442f,{0x80,0xc4,0x8a,0x59,0xc3,0x0c,0x46,0x3b}};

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

/* Seperti konversi di atas, tetapi string kosong sah (bukan NULL). */
static wchar_t *bs_wide_or_empty(const uint8_t *text, uint64_t len) {
    if (len == 0) return (wchar_t *)calloc(1, sizeof(wchar_t));
    return bs_utf8_bs_utf8_to_wide(text, len);
}

typedef struct BsWindowScan {
    BsBuffer out;
    HWND foreground;
    size_t count;
} BsWindowScan;

static bool bs_is_app_window(HWND hwnd) {
    if (!IsWindowVisible(hwnd) || hwnd == g_bridge_window) return false;
    LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex_style & WS_EX_TOOLWINDOW) return false;
    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner && !(ex_style & WS_EX_APPWINDOW)) return false;
    if (GetWindowTextLengthW(hwnd) <= 0) return false;
    wchar_t cls[64] = {0};
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    return true;
}

static BOOL CALLBACK bs_enum_window(HWND hwnd, LPARAM param) {
    BsWindowScan *scan = (BsWindowScan *)param;
    if (scan->count >= BS_MAX_WINDOWS) return FALSE;
    if (!bs_is_app_window(hwnd)) return TRUE;

    wchar_t title[BS_MAX_TITLE];
    if (GetWindowTextW(hwnd, title, (int)(sizeof(title) / sizeof(title[0]))) <= 0) return TRUE;
    if (wcscmp(title, L"Blood Desktop") == 0) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    unsigned flags = 0;
    if (hwnd == scan->foreground) flags |= 1u;
    if (IsIconic(hwnd)) flags |= 2u;
    if (pid == GetCurrentProcessId()) flags |= 4u;

    char head[96];
    int head_len = snprintf(
        head, sizeof(head), "%llu\t%lu\t%u\t",
        (unsigned long long)(uintptr_t)hwnd, (unsigned long)pid, flags);
    if (head_len <= 0) return TRUE;
    bs_buffer_append_n(&scan->out, head, (size_t)head_len);
    bs_buffer_append_utf16(&scan->out, title);
    bs_buffer_append(&scan->out, "\t");
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        wchar_t exe[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(process, 0, exe, &n)) bs_buffer_append_utf16(&scan->out, exe);
        CloseHandle(process);
    }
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

static IAudioEndpointVolume *bs_endpoint_volume(void) {
    IMMDeviceEnumerator *list = NULL;
    IMMDevice *device = NULL;
    IAudioEndpointVolume *volume = NULL;
    if (FAILED(CoCreateInstance(&BS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
            &BS_IID_IMMDeviceEnumerator, (void **)&list)) || !list) return NULL;
    if (SUCCEEDED(list->lpVtbl->GetDefaultAudioEndpoint(list, eRender, eMultimedia, &device)) && device) {
        device->lpVtbl->Activate(device, &BS_IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&volume);
        device->lpVtbl->Release(device);
    }
    list->lpVtbl->Release(list);
    return volume;
}

/* wininet tidak ada di daftar libs manifest, jadi dimuat saat jalan. */
static bool bs_online(void) {
    typedef BOOL (WINAPI *StateFn)(LPDWORD, DWORD);
    static StateFn state = NULL;
    if (!state) {
        HMODULE module = LoadLibraryW(L"wininet.dll");
        if (module) state = (StateFn)(void *)GetProcAddress(module, "InternetGetConnectedState");
    }
    DWORD flags = 0;
    return state && state(&flags, 0);
}

static bool bs_apps_use_light(void) {
    DWORD value = 0, bytes = sizeof(value);
    LONG rc = RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &value, &bytes);
    return rc == ERROR_SUCCESS && value != 0;
}

/* Aplikasi layar penuh (video, game): taskbar harus menyingkir seperti di Windows. */
static bool bs_foreground_fullscreen(void) {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[64] = {0};
    GetClassNameW(fg, cls, 64);
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) return false;
    if ((GetWindowLongPtrW(fg, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;
    MONITORINFO mi = {0};
    mi.cbSize = sizeof(mi);
    RECT r;
    if (!GetWindowRect(fg, &r) || !GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top
        && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

int32_t blood_shell_win32_status_snapshot(uint64_t *out_token, uint64_t *out_len) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    TIME_ZONE_INFORMATION zone;
    DWORD zone_state = GetTimeZoneInformation(&zone);
    long bias = zone.Bias + (zone_state == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightBias : zone.StandardBias);
    SYSTEM_POWER_STATUS power;
    bool have_power = GetSystemPowerStatus(&power) != 0;
    int battery = have_power && power.BatteryLifePercent != 255 && !(power.BatteryFlag & 128)
        ? power.BatteryLifePercent : -1;
    int ac = have_power ? (power.ACLineStatus == 1 ? 1 : 0) : 0;
    RECT work = {0};
    POINT cursor = {0};
    GetCursorPos(&cursor);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int volume = -1, muted = 0;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IAudioEndpointVolume *endpoint = bs_endpoint_volume();
    if (endpoint) {
        float level = 0.0f;
        BOOL mute = FALSE;
        if (SUCCEEDED(endpoint->lpVtbl->GetMasterVolumeLevelScalar(endpoint, &level)))
            volume = (int)(level * 100.0f + 0.5f);
        if (SUCCEEDED(endpoint->lpVtbl->GetMute(endpoint, &mute))) muted = mute ? 1 : 0;
        endpoint->lpVtbl->Release(endpoint);
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    int online = bs_online() ? 1 : 0;
    char text[512];
    int len = snprintf(
        text, sizeof(text),
        "time=%02u.%02u\ndate=%04u-%02u-%02u\nbattery=%d\nac=%d\nexplorer=%d\ncursor=%ld,%ld\n"
        "screen=%d,%d\nwork=%ld,%ld,%ld,%ld\ndpi=%u\nvolume=%d\nmuted=%d\nonline=%d\nlight=%d\nbias=%ld\nfullscreen=%d\n",
        now.wHour, now.wMinute, now.wYear, now.wMonth, now.wDay,
        battery, ac, blood_shell_win32_explorer_running(), cursor.x, cursor.y,
        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
        work.left, work.top, work.right, work.bottom,
        GetDpiForSystem(), volume, muted, online, bs_apps_use_light() ? 1 : 0, bias,
        bs_foreground_fullscreen() ? 1 : 0);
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
            L"-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File \"%s\" -Mode Update -InstallDir \"%s\" -CurrentVersion \"0.6.3\"",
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



/* Shortcut desktop/Explorer sering .lnk tanpa IconLocation eksplisit.
   Factory pada .lnk memberi ikon generik, jadi target/IconLocation wajib
   diselesaikan di sini untuk semua pemanggil, bukan hanya Start. */
static void bs_resolve_icon_wide(const wchar_t *wide, wchar_t *answer, size_t cap) {
    wcsncpy(answer, wide, cap - 1);
    answer[cap - 1] = 0;
    size_t len = wcslen(wide);
    if (len > 4 && _wcsicmp(wide + len - 4, L".url") == 0) {
        wchar_t icon[MAX_PATH * 2] = {0};
        if (GetPrivateProfileStringW(L"InternetShortcut", L"IconFile", L"", icon,
                (DWORD)(sizeof(icon) / sizeof(icon[0])), wide) && icon[0]) {
            wchar_t expanded[MAX_PATH * 2] = {0};
            ExpandEnvironmentStringsW(icon, expanded,
                (DWORD)(sizeof(expanded) / sizeof(expanded[0])));
            int index = GetPrivateProfileIntW(L"InternetShortcut", L"IconIndex", 0, wide);
            _snwprintf(answer, cap - 1, L"%s,%d", expanded, index);
            answer[cap - 1] = 0;
        }
        return;
    }
    if (!(len > 4 && _wcsicmp(wide + len - 4, L".lnk") == 0)) return;
    IShellLinkW *link = NULL;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
            &IID_IShellLinkW, (void **)&link)) || !link) return;
    IPersistFile *file = NULL;
    if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file) {
        if (SUCCEEDED(file->lpVtbl->Load(file, wide, STGM_READ))) {
            wchar_t icon[MAX_PATH * 2] = {0};
            int index = 0;
            if (SUCCEEDED(link->lpVtbl->GetIconLocation(link, icon,
                    (int)(sizeof(icon) / sizeof(icon[0])), &index)) && icon[0]) {
                wchar_t expanded[MAX_PATH * 2] = {0};
                ExpandEnvironmentStringsW(icon, expanded,
                    (DWORD)(sizeof(expanded) / sizeof(expanded[0])));
                _snwprintf(answer, cap - 1, L"%s,%d", expanded, index);
                answer[cap - 1] = 0;
            } else {
                wchar_t target[MAX_PATH * 2] = {0};
                WIN32_FIND_DATAW found = {0};
                if (SUCCEEDED(link->lpVtbl->GetPath(link, target,
                        (int)(sizeof(target) / sizeof(target[0])), &found, 0)) && target[0]) {
                    wcsncpy(answer, target, cap - 1);
                    answer[cap - 1] = 0;
                }
            }
        }
        file->lpVtbl->Release(file);
    }
    link->lpVtbl->Release(link);
}

int32_t blood_shell_win32_resolve_icon(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    if (!out_token || !out_len) return -2;
    *out_token = 0;
    *out_len = 0;
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t answer[MAX_PATH * 2];
    bs_resolve_icon_wide(wide, answer, sizeof(answer) / sizeof(answer[0]));
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    free(wide);
    BsBuffer out = {0};
    bs_buffer_append_utf16(&out, answer);
    int32_t result = out.failed ? -3 : bs_publish_result(out.data ? out.data : "", out.len, out_token, out_len);
    free(out.data);
    return result;
}


static bool bs_bitmap_to_rgba(HBITMAP bitmap, int size, uint8_t *out) {
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    uint8_t *bgra = (uint8_t *)calloc((size_t)size * size, 4);
    if (!bgra) return false;
    HDC dc = GetDC(NULL);
    int lines = GetDIBits(dc, bitmap, 0, (UINT)size, bgra, &bmi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    if (lines != size) { free(bgra); return false; }
    bool has_alpha = false;
    for (int i = 0; i < size * size; i++) if (bgra[i * 4 + 3]) { has_alpha = true; break; }
    for (int i = 0; i < size * size; i++) {
        uint8_t *src = bgra + i * 4, *dst = out + i * 4;
        unsigned a = has_alpha ? src[3] : 255u;
        /* IShellItemImageFactory memberi alpha premultiplied; ui minta straight alpha. */
        for (int c = 0; c < 3; c++) {
            unsigned v = src[2 - c];
            if (has_alpha && a && a < 255u) { v = v * 255u / a; if (v > 255u) v = 255u; }
            dst[c] = (uint8_t)v;
        }
        dst[3] = (uint8_t)a;
    }
    free(bgra);
    return true;
}

static bool bs_icon_from_factory(const wchar_t *path, int size, uint8_t *out) {
    IShellItemImageFactory *factory = NULL;
    if (FAILED(SHCreateItemFromParsingName(path, NULL, &BS_IID_IShellItemImageFactory, (void **)&factory)) || !factory)
        return false;
    HBITMAP bitmap = NULL;
    SIZE want = { size, size };
    bool ok = false;
    if (SUCCEEDED(factory->lpVtbl->GetImage(factory, want, SIIGBF_ICONONLY | SIIGBF_RESIZETOFIT, &bitmap)) && bitmap) {
        BITMAP info = {0};
        if (GetObjectW(bitmap, sizeof(info), &info) && info.bmWidth == size && abs(info.bmHeight) == size)
            ok = bs_bitmap_to_rgba(bitmap, size, out);
        DeleteObject(bitmap);
    }
    factory->lpVtbl->Release(factory);
    return ok;
}

static bool bs_icon_from_handle(HICON icon, int size, uint8_t *out) {
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    bool ok = false;
    if (bitmap && bits) {
        HGDIOBJ old = SelectObject(dc, bitmap);
        memset(bits, 0, (size_t)size * size * 4);
        DrawIconEx(dc, 0, 0, icon, size, size, 0, NULL, DI_NORMAL);
        GdiFlush();
        uint8_t *src = (uint8_t *)bits;
        for (int i = 0; i < size * size; i++) {
            uint8_t *px = src + i * 4, *dst = out + i * 4;
            dst[0] = px[2]; dst[1] = px[1]; dst[2] = px[0];
            dst[3] = px[3] ? px[3] : ((px[0] || px[1] || px[2]) ? 255 : 0);
        }
        SelectObject(dc, old);
        ok = true;
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return ok;
}

int32_t blood_shell_win32_icon_rgba(
    const uint8_t *path, uint64_t path_len, uint32_t size, uint8_t *out, uint64_t out_cap
) {
    if (!out || size < 16 || size > 256 || out_cap < (uint64_t)size * size * 4u) return -2;
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool ok = false;
    wchar_t resolved[MAX_PATH * 2];
    bs_resolve_icon_wide(wide, resolved, sizeof(resolved) / sizeof(resolved[0]));
    wchar_t *comma = wcsrchr(resolved, L',');
    /* ",N" hanya indeks ikon bila SEMUA sisanya angka; "laporan,2024.pdf" tetap jalur. */
    bool indexed = false;
    if (comma && comma[1]) {
        const wchar_t *digit = comma + 1 + (comma[1] == L'-' ? 1 : 0);
        indexed = *digit != 0;
        for (; *digit; digit++) if (*digit < L'0' || *digit > L'9') indexed = false;
    }
    if (indexed) {
        HICON icon = NULL;
        *comma = 0;
        PrivateExtractIconsW(resolved, _wtoi(comma + 1), (int)size, (int)size, &icon, NULL, 1, 0);
        if (icon) { ok = bs_icon_from_handle(icon, (int)size, out); DestroyIcon(icon); }
        if (!ok) ok = bs_icon_from_factory(resolved, (int)size, out);
    } else {
        ok = bs_icon_from_factory(resolved, (int)size, out);
        if (!ok) {
            SHFILEINFOW info = {0};
            if (SHGetFileInfoW(resolved, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon) {
                ok = bs_icon_from_handle(info.hIcon, (int)size, out);
                DestroyIcon(info.hIcon);
            }
        }
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    free(wide);
    return ok ? 0 : -3;
}

int32_t blood_shell_win32_wallpaper_path(uint64_t *out_token, uint64_t *out_len) {
    wchar_t path[MAX_PATH] = {0};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, path, 0)) path[0] = 0;
    BsBuffer out = {0};
    bs_buffer_append_utf16(&out, path);
    int32_t rc = out.failed ? -3 : bs_publish_result(out.data ? out.data : "", out.len, out_token, out_len);
    free(out.data);
    return rc;
}

int32_t blood_shell_win32_link_target(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(path, path_len);
    if (!wide) return -2;
    wchar_t target[MAX_PATH * 2] = {0};
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellLinkW *link = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
            &IID_IShellLinkW, (void **)&link)) && link) {
        IPersistFile *file = NULL;
        if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &IID_IPersistFile, (void **)&file)) && file) {
            if (SUCCEEDED(file->lpVtbl->Load(file, wide, STGM_READ))) {
                WIN32_FIND_DATAW found = {0};
                if (FAILED(link->lpVtbl->GetPath(link, target, MAX_PATH * 2, &found, 0))) target[0] = 0;
            }
            file->lpVtbl->Release(file);
        }
        link->lpVtbl->Release(link);
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    free(wide);
    BsBuffer out = {0};
    bs_buffer_append_utf16(&out, target);
    int32_t rc = out.failed ? -3 : bs_publish_result(out.data ? out.data : "", out.len, out_token, out_len);
    free(out.data);
    return rc;
}

/* ---- Ikon .ico di samping exe (folder icons\) --------------------------- */

static HICON bs_load_ico(const wchar_t *name, int size) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return NULL;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash) return NULL;
    *slash = 0;
    wchar_t full[MAX_PATH];
    if (_snwprintf(full, MAX_PATH, L"%s\\icons\\%s", path, name) < 0) return NULL;
    full[MAX_PATH - 1] = 0;
    return (HICON)LoadImageW(NULL, full, IMAGE_ICON, size, size, LR_LOADFROMFILE);
}

static void bs_set_window_icon(HWND hwnd, const wchar_t *name) {
    if (GetPropW(hwnd, L"BloodShellIcon")) return;
    HICON small_icon = bs_load_ico(name, GetSystemMetrics(SM_CXSMICON));
    HICON big_icon = bs_load_ico(name, GetSystemMetrics(SM_CXICON));
    if (small_icon) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
    if (big_icon) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big_icon);
    if (small_icon || big_icon) SetPropW(hwnd, L"BloodShellIcon", (HANDLE)1);
}

/* ---- Peran window: desktop, taskbar, flyout ---------------------------- */

static LRESULT CALLBACK bs_role_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    WNDPROC previous = (WNDPROC)GetPropW(hwnd, L"BloodShellProc");
    UINT role = (UINT)(uintptr_t)GetPropW(hwnd, L"BloodShellRole");
    if (role == BS_ROLE_DESKTOP && message == WM_WINDOWPOSCHANGING) {
        WINDOWPOS *pos = (WINDOWPOS *)lparam;
        if (blood_shell_win32_explorer_running() != 1) {
            pos->hwndInsertAfter = HWND_BOTTOM;
            pos->flags &= ~SWP_NOZORDER;
        } else if (GetPropW(hwnd, L"BloodShellPlaced")) {
            /* Pratinjau di atas Explorer: klik desktop tidak boleh menutupi aplikasi. */
            pos->flags |= SWP_NOZORDER;
        }
    }
    /* Acrylic DWM menjadi warna solid saat window dianggap tidak aktif. */
    if (role != BS_ROLE_DESKTOP && message == WM_NCACTIVATE) wparam = TRUE;
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)previous);
        RemovePropW(hwnd, L"BloodShellProc");
        RemovePropW(hwnd, L"BloodShellRole");
        RemovePropW(hwnd, L"BloodShellPlaced");
    }
    return previous ? CallWindowProcW(previous, hwnd, message, wparam, lparam)
                    : DefWindowProcW(hwnd, message, wparam, lparam);
}

typedef struct BsFind { const wchar_t *title; HWND hwnd; } BsFind;

static BOOL CALLBACK bs_find_thread_window(HWND hwnd, LPARAM param) {
    BsFind *find = (BsFind *)param;
    wchar_t title[128] = {0};
    GetWindowTextW(hwnd, title, 128);
    if (wcscmp(title, find->title) == 0) { find->hwnd = hwnd; return FALSE; }
    return TRUE;
}

static HWND bs_own_window(const wchar_t *title) {
    BsFind find = { title, NULL };
    EnumThreadWindows(GetCurrentThreadId(), bs_find_thread_window, (LPARAM)&find);
    return find.hwnd;
}

static void bs_reserve_work_area(HWND hwnd) {
    if (g_work_changed || blood_shell_win32_explorer_running() == 1) return;
    MONITORINFO mi = {0};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &g_saved_work, 0);
    RECT work = mi.rcMonitor;
    work.bottom -= MulDiv(BS_TASKBAR_DIP, (int)GetDpiForWindow(hwnd), 96);
    g_work_changed = SystemParametersInfoW(SPI_SETWORKAREA, 0, &work, SPIF_SENDCHANGE) != 0;
}

int32_t blood_shell_win32_window_role(const uint8_t *title, uint64_t title_len, uint32_t role) {
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(title, title_len);
    if (!wide) return -2;
    HWND hwnd = bs_own_window(wide);
    free(wide);
    if (!hwnd) return -3;
    if (!GetPropW(hwnd, L"BloodShellProc")) {
        SetPropW(hwnd, L"BloodShellRole", (HANDLE)(uintptr_t)role);
        LONG_PTR previous = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        SetPropW(hwnd, L"BloodShellProc", (HANDLE)previous);
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)bs_role_proc);
    }
    if (role == BS_ROLE_EXPLORER) {
        bs_set_window_icon(hwnd, L"Explorer.ico");
        return 0;
    }
    int corner = role == BS_ROLE_FLYOUT ? 2 /* ROUND */ : 1 /* DONOTROUND */;
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner));
    if (role == BS_ROLE_DESKTOP) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, (LONG_PTR)(WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN));
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, (ex | WS_EX_TOOLWINDOW) & ~(LONG_PTR)WS_EX_APPWINDOW);
        COLORREF none = 0xFFFFFFFE;
        DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &none, sizeof(none));
        MONITORINFO mi = {0};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowPos(hwnd, blood_shell_win32_explorer_running() == 1 ? HWND_TOP : HWND_BOTTOM,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_FRAMECHANGED | SWP_NOACTIVATE);
        }
        SetPropW(hwnd, L"BloodShellPlaced", (HANDLE)(uintptr_t)1);
    } else if (role == BS_ROLE_TASKBAR) {
        bs_reserve_work_area(hwnd);
    }
    return 0;
}

int32_t blood_shell_win32_focus_window(const uint8_t *title, uint64_t title_len) {
    wchar_t *wide = bs_utf8_bs_utf8_to_wide(title, title_len);
    if (!wide) return -2;
    HWND hwnd = bs_own_window(wide);
    free(wide);
    if (!hwnd) return -3;
    return SetForegroundWindow(hwnd) ? 0 : -3;
}

static LRESULT CALLBACK bs_key_hook(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT *key = (const KBDLLHOOKSTRUCT *)lparam;
        bool down = wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN;
        bool is_win = key->vkCode == VK_LWIN || key->vkCode == VK_RWIN;
        if (is_win && down) {
            if (!g_win_down) { g_win_down = true; g_win_used = false; }
        } else if (is_win) {
            if (g_win_down && !g_win_used) bs_push_event(BS_EVENT_WIN_KEY);
            g_win_down = false;
        } else if (down && g_win_down) {
            g_win_used = true;
            if (key->vkCode == 'E') { bs_push_event(BS_EVENT_WIN_E); return 1; }
            if (key->vkCode == 'D') { bs_push_event(BS_EVENT_WIN_D); return 1; }
        }
    }
    return CallNextHookEx(g_key_hook, code, wparam, lparam);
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
    HICON tray_icon = bs_load_ico(L"Explorer.ico", GetSystemMetrics(SM_CXSMICON));
    tray.hIcon = tray_icon ? tray_icon : LoadIconW(NULL, IDI_APPLICATION);
    wcsncpy(tray.szTip, L"Blood Shell", sizeof(tray.szTip) / sizeof(tray.szTip[0]) - 1);
    Shell_NotifyIconW(NIM_ADD, &tray);
    tray.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &tray);

    /* Tombol Windows hanya diambil alih saat Blood Shell benar-benar menjadi shell. */
    if (blood_shell_win32_explorer_running() != 1) {
        g_key_hook = SetWindowsHookExW(WH_KEYBOARD_LL, bs_key_hook, instance, 0);
    }

    InterlockedExchange(&g_bridge_running, 1);
    if (g_ready) SetEvent(g_ready);

    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (g_key_hook) { UnhookWindowsHookEx(g_key_hook); g_key_hook = NULL; }
    Shell_NotifyIconW(NIM_DELETE, &tray);
    if (tray_icon) DestroyIcon(tray_icon);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_LAUNCHER);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_FILES);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_QUIT);
    UnregisterHotKey(g_bridge_window, BS_HOTKEY_PRINTSCREEN);
    g_bridge_window = NULL;
    InterlockedExchange(&g_bridge_running, 0);
    return 0;
}

int32_t blood_shell_win32_start(void) {
    /* Tanpa ini status pertama melaporkan ukuran layar tervirtualisasi (salah di 125%/150%). */
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    /* ClearType mengalokasi atlas RGBA 2048x2048 plus buffer upload-nya,
       32 MB per window. Shell ini mengejar ringan, jadi teks memakai
       antialias grayscale dari atlas R8 yang memang sudah ada. */
    SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "0");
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

/* Lepas halaman transien (dekode wallpaper, ekstraksi ikon, window flyout
   yang sudah tutup) kembali ke Windows. Halaman yang masih dipakai akan
   fault masuk lagi saat disentuh; commit tidak berubah. */
int32_t blood_shell_win32_trim_memory(void) {
    return SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1) ? 0 : -1;
}

int32_t blood_shell_win32_stop(void) {
    if (g_work_changed) {
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &g_saved_work, SPIF_SENDCHANGE);
        g_work_changed = false;
    }
    if (g_bridge_window) PostMessageW(g_bridge_window, WM_CLOSE, 0, 0);
    if (g_thread) {
        WaitForSingleObject(g_thread, 3000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    return 0;
}

/* ---- Aksi -------------------------------------------------------------- */

static int bs_file_op(UINT func, const wchar_t *from, const wchar_t *to, FILEOP_FLAGS flags) {
    /* SHFileOperation meminta daftar yang diakhiri dua NUL. */
    size_t n = wcslen(from), m = to ? wcslen(to) : 0;
    wchar_t *a = (wchar_t *)calloc(n + 2, sizeof(wchar_t));
    wchar_t *b = (wchar_t *)calloc(m + 2, sizeof(wchar_t));
    int rc = -1;
    if (a && b) {
        memcpy(a, from, n * sizeof(wchar_t));
        if (to) memcpy(b, to, m * sizeof(wchar_t));
        SHFILEOPSTRUCTW op = {0};
        op.wFunc = func;
        op.pFrom = a;
        op.pTo = to ? b : NULL;
        op.fFlags = flags;
        rc = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted ? 0 : -1;
    }
    free(a);
    free(b);
    return rc;
}

static HGLOBAL bs_global_copy(const void *data, size_t bytes) {
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!handle) return NULL;
    void *target = GlobalLock(handle);
    if (!target) { GlobalFree(handle); return NULL; }
    memcpy(target, data, bytes);
    GlobalUnlock(handle);
    return handle;
}

static int bs_clip_text(const wchar_t *text) {
    if (!OpenClipboard(g_bridge_window)) return -1;
    EmptyClipboard();
    HGLOBAL h = bs_global_copy(text, (wcslen(text) + 1) * sizeof(wchar_t));
    int rc = h && SetClipboardData(CF_UNICODETEXT, h) ? 0 : -1;
    CloseClipboard();
    return rc;
}

/* Clipboard CF_HDROP: salin/tempel nyambung dengan Explorer Windows. */
static int bs_clip_file(const wchar_t *path, bool cut) {
    size_t n = wcslen(path);
    size_t bytes = sizeof(DROPFILES) + (n + 2) * sizeof(wchar_t);
    DROPFILES *drop = (DROPFILES *)calloc(1, bytes);
    if (!drop) return -1;
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    memcpy((uint8_t *)drop + sizeof(DROPFILES), path, n * sizeof(wchar_t));
    int rc = -1;
    if (OpenClipboard(g_bridge_window)) {
        EmptyClipboard();
        HGLOBAL files = bs_global_copy(drop, bytes);
        DWORD effect = cut ? 2u : 5u;
        HGLOBAL pref = bs_global_copy(&effect, sizeof(effect));
        if (files && SetClipboardData(CF_HDROP, files)) rc = 0;
        if (pref) SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), pref);
        CloseClipboard();
    }
    free(drop);
    return rc;
}

static int bs_paste_files(const wchar_t *folder) {
    if (!OpenClipboard(g_bridge_window)) return -1;
    HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
    if (!drop) { CloseClipboard(); return -1; }
    bool move = false;
    HANDLE pref = GetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"));
    if (pref) {
        DWORD *effect = (DWORD *)GlobalLock(pref);
        if (effect) { move = (*effect & 2u) != 0; GlobalUnlock(pref); }
    }
    UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, NULL, 0);
    wchar_t (*names)[MAX_PATH] = count ? calloc(count, sizeof(*names)) : NULL;
    UINT got = 0;
    for (UINT i = 0; names && i < count; i++)
        if (DragQueryFileW(drop, i, names[got], MAX_PATH)) got++;
    CloseClipboard();
    int rc = got ? 0 : -1;
    for (UINT i = 0; i < got; i++) {
        if (bs_file_op(move ? FO_MOVE : FO_COPY, names[i], folder, FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION) != 0)
            rc = -1;
    }
    free(names);
    if (move && rc == 0 && OpenClipboard(g_bridge_window)) { EmptyClipboard(); CloseClipboard(); }
    return rc;
}

static int bs_shutdown(UINT code) {
    HANDLE token;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        TOKEN_PRIVILEGES tp = {0};
        LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &tp.Privileges[0].Luid);
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &tp, 0, NULL, NULL);
        CloseHandle(token);
    }
    UINT flags = code == 10 ? EWX_REBOOT : code == 11 ? EWX_SHUTDOWN : EWX_LOGOFF;
    return ExitWindowsEx(flags | EWX_FORCEIFHUNG, SHTDN_REASON_MAJOR_OTHER) ? 0 : -1;
}

static HWND g_minimized[BS_MAX_WINDOWS];
static size_t g_minimized_count = 0;

static BOOL CALLBACK bs_minimize_one(HWND hwnd, LPARAM unused) {
    (void)unused;
    if (bs_is_app_window(hwnd) && !IsIconic(hwnd) && g_minimized_count < BS_MAX_WINDOWS) {
        g_minimized[g_minimized_count++] = hwnd;
        ShowWindowAsync(hwnd, SW_MINIMIZE);
    }
    return TRUE;
}

static int bs_toggle_desktop(void) {
    size_t before = g_minimized_count;
    g_minimized_count = 0;
    EnumWindows(bs_minimize_one, 0);
    if (g_minimized_count == 0) {
        /* Semua sudah terminimize: kembalikan yang tadi kita sembunyikan. */
        for (size_t i = before; i > 0; i--)
            if (IsWindow(g_minimized[i - 1])) ShowWindowAsync(g_minimized[i - 1], SW_RESTORE);
    }
    return 0;
}

static int bs_volume(int percent, bool toggle_mute) {
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IAudioEndpointVolume *v = bs_endpoint_volume();
    int rc = -1;
    if (v) {
        if (toggle_mute) {
            BOOL mute = FALSE;
            v->lpVtbl->GetMute(v, &mute);
            rc = SUCCEEDED(v->lpVtbl->SetMute(v, !mute, NULL)) ? 0 : -1;
        } else {
            if (percent < 0) percent = 0;
            if (percent > 100) percent = 100;
            rc = SUCCEEDED(v->lpVtbl->SetMasterVolumeLevelScalar(v, (float)percent / 100.0f, NULL)) ? 0 : -1;
        }
        v->lpVtbl->Release(v);
    }
    if (init == S_OK || init == S_FALSE) CoUninitialize();
    return rc;
}

int blood_shell_win32_action(uint32_t code, const uint8_t *path, uint64_t plen, const uint8_t *dest, uint64_t dlen) {
    /* String kosong sah: kunci layar, tidur, dll. tidak punya argumen. */
    wchar_t *p = bs_wide_or_empty(path, plen), *d = bs_wide_or_empty(dest, dlen);
    int rc = -1;
    if (!p || !d) { free(p); free(d); return -1; }
    HWND target = (HWND)(uintptr_t)wcstoull(p, NULL, 10);
    switch (code) {
    case 1: rc = bs_clip_text(p); break;
    case 2: if (p[0]) rc = bs_file_op(FO_DELETE, p, NULL, FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING); break;
    case 3: {
        SHELLEXECUTEINFOW ei = {0};
        ei.cbSize = sizeof(ei);
        ei.lpVerb = L"properties";
        ei.lpFile = p;
        ei.nShow = SW_SHOW;
        ei.fMask = SEE_MASK_INVOKEIDLIST;
        rc = ShellExecuteExW(&ei) ? 0 : -1;
        break;
    }
    case 7: if (p[0] && d[0]) rc = MoveFileW(p, d) ? 0 : -1; break;
    case 8: rc = LockWorkStation() ? 0 : -1; break;
    case 9: rc = SetSuspendState(FALSE, FALSE, FALSE) ? 0 : -1; break;
    case 10: case 11: case 12: rc = bs_shutdown(code); break;
    case 16: if (IsWindow(target)) rc = ShowWindowAsync(target, SW_MINIMIZE) ? 0 : -1; break;
    case 17: rc = bs_toggle_desktop(); break;
    case 19: rc = (INT_PTR)ShellExecuteW(NULL, L"runas", p, NULL, NULL, SW_SHOWNORMAL) > 32 ? 0 : -1; break;
    case 20: if (p[0]) rc = bs_clip_file(p, wcscmp(d, L"cut") == 0); break;
    case 21: if (d[0]) rc = bs_paste_files(d); break;
    case 22: rc = bs_volume(_wtoi(p), false); break;
    case 23: rc = bs_volume(0, true); break;
    case 24: {
        /* Terminal di folder p; jatuh ke cmd bila Windows Terminal tidak ada. */
        wchar_t args[MAX_PATH + 8];
        _snwprintf(args, MAX_PATH + 7, L"-d \"%s\"", p);
        args[MAX_PATH + 7] = 0;
        rc = (INT_PTR)ShellExecuteW(NULL, L"open", L"wt.exe", args, p, SW_SHOWNORMAL) > 32 ? 0 : -1;
        if (rc != 0)
            rc = (INT_PTR)ShellExecuteW(NULL, L"open", L"cmd.exe", NULL, p, SW_SHOWNORMAL) > 32 ? 0 : -1;
        break;
    }
    default: break;
    }
    free(p);
    free(d);
    return rc;
}
