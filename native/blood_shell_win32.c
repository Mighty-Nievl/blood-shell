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

static wchar_t *bs_utf8_to_wide(const uint8_t *text, uint64_t len) {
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
    wchar_t *wide = bs_utf8_to_wide(path, path_len);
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
    if (_snwprintf(script, MAX_PATH, L"%s\\UPDATE.ps1", exe_path) < 0) return -3;
    if (GetFileAttributesW(script) == INVALID_FILE_ATTRIBUTES) return -4;
    if (_snwprintf(
            args, sizeof(args) / sizeof(args[0]),
            L"-NoProfile -ExecutionPolicy Bypass -File \"%s\" -InstallDir \"%s\"",
            script, exe_path) < 0) return -3;
    HINSTANCE result = ShellExecuteW(NULL, L"open", L"powershell.exe", args, exe_path, SW_SHOWNORMAL);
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
        wchar_t *wide_path = bs_utf8_to_wide(path, path_len);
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

int32_t blood_shell_win32_resolve_icon(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    if (!out_token || !out_len) return -2;
    *out_token = 0;
    *out_len = 0;
    wchar_t *wide = bs_utf8_to_wide(path, path_len);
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
