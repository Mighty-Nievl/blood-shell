#include "blood_shell_win32.h"

#include <stddef.h>

static int32_t unsupported_snapshot(uint64_t *out_token, uint64_t *out_len) {
    if (out_token) *out_token = 0;
    if (out_len) *out_len = 0;
    return -1;
}

int32_t blood_shell_win32_start(void) { return -1; }
int32_t blood_shell_win32_stop(void) { return 0; }
int32_t blood_shell_win32_trim_memory(void) { return 0; }

int32_t blood_shell_win32_poll_event(uint32_t *out_code) {
    if (out_code) *out_code = 0;
    return 0;
}

int32_t blood_shell_win32_windows_snapshot(uint64_t *out_token, uint64_t *out_len) {
    return unsupported_snapshot(out_token, out_len);
}

int32_t blood_shell_win32_status_snapshot(uint64_t *out_token, uint64_t *out_len) {
    return unsupported_snapshot(out_token, out_len);
}

uint64_t blood_shell_win32_result_copy(uint64_t token, uint8_t *out, uint64_t out_cap) {
    (void)token;
    (void)out;
    (void)out_cap;
    return 0;
}

void blood_shell_win32_result_free(uint64_t token) { (void)token; }
int32_t blood_shell_win32_activate_window(uint64_t hwnd) { (void)hwnd; return -1; }
int32_t blood_shell_win32_close_window(uint64_t hwnd) { (void)hwnd; return -1; }

int32_t blood_shell_win32_open_path(const uint8_t *path, uint64_t path_len) {
    (void)path;
    (void)path_len;
    return -1;
}

int32_t blood_shell_win32_resolve_icon(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    (void)path;
    (void)path_len;
    return unsupported_snapshot(out_token, out_len);
}

int32_t blood_shell_win32_icon_rgba(
    const uint8_t *path, uint64_t path_len, uint32_t size, uint8_t *out, uint64_t out_cap
) {
    (void)path; (void)path_len; (void)size; (void)out; (void)out_cap; return -1;
}

int32_t blood_shell_win32_wallpaper_path(uint64_t *out_token, uint64_t *out_len) {
    return unsupported_snapshot(out_token, out_len);
}

int32_t blood_shell_win32_link_target(
    const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len
) {
    (void)path; (void)path_len;
    return unsupported_snapshot(out_token, out_len);
}

int32_t blood_shell_win32_window_role(const uint8_t *title, uint64_t title_len, uint32_t role) {
    (void)title; (void)title_len; (void)role; return -1;
}

int32_t blood_shell_win32_focus_window(const uint8_t *title, uint64_t title_len) {
    (void)title; (void)title_len; return -1;
}

int32_t blood_shell_win32_launch_update(void) { return -1; }
int32_t blood_shell_win32_start_explorer(void) { return -1; }
int32_t blood_shell_win32_explorer_running(void) { return -1; }

int32_t blood_shell_win32_shell_registry(
    uint32_t action,
    const uint8_t *path,
    uint64_t path_len,
    uint64_t *out_token,
    uint64_t *out_len
) {
    (void)action;
    (void)path;
    (void)path_len;
    return unsupported_snapshot(out_token, out_len);
}

int blood_shell_win32_action(uint32_t c, const uint8_t *p, uint64_t pl, const uint8_t *d, uint64_t dl) {
    (void)c; (void)p; (void)pl; (void)d; (void)dl; return -1;
}
