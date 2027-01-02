#ifndef BLOOD_SHELL_WIN32_H
#define BLOOD_SHELL_WIN32_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return 0 on success, negative on failure, -1 when unsupported. */
int32_t blood_shell_win32_start(void);
int32_t blood_shell_win32_stop(void);
int32_t blood_shell_win32_trim_memory(void);

/* Returns 1 and fills out_code when an event is queued, 0 when empty. */
int32_t blood_shell_win32_poll_event(uint32_t *out_code);

/* Snapshot calls return a malloc-owned UTF-8 buffer through token/length.
   Copy it with result_copy, then always call result_free. */
int32_t blood_shell_win32_windows_snapshot(uint64_t *out_token, uint64_t *out_len);
int32_t blood_shell_win32_status_snapshot(uint64_t *out_token, uint64_t *out_len);
uint64_t blood_shell_win32_result_copy(uint64_t token, uint8_t *out, uint64_t out_cap);
void blood_shell_win32_result_free(uint64_t token);

int32_t blood_shell_win32_activate_window(uint64_t hwnd);
int32_t blood_shell_win32_close_window(uint64_t hwnd);
int32_t blood_shell_win32_open_path(const uint8_t *path, uint64_t path_len);
int32_t blood_shell_win32_resolve_icon(const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len);
int32_t blood_shell_win32_icon_rgba(const uint8_t *path, uint64_t path_len, uint32_t size, uint8_t *out, uint64_t out_cap);
int32_t blood_shell_win32_wallpaper_path(uint64_t *out_token, uint64_t *out_len);
int32_t blood_shell_win32_link_target(const uint8_t *path, uint64_t path_len, uint64_t *out_token, uint64_t *out_len);
/* role: 1 = desktop, 2 = taskbar, 3 = flyout/menu. Panggil dari thread UI. */
int32_t blood_shell_win32_window_role(const uint8_t *title, uint64_t title_len, uint32_t role);
int32_t blood_shell_win32_focus_window(const uint8_t *title, uint64_t title_len);
int32_t blood_shell_win32_launch_update(void);
int32_t blood_shell_win32_start_explorer(void);
int32_t blood_shell_win32_explorer_running(void);
int blood_shell_win32_action(uint32_t code, const uint8_t *path, uint64_t path_len, const uint8_t *dest, uint64_t dest_len);

/* action: 0 = read current shell, 1 = install path as user shell,
   2 = restore the backed-up shell (or explorer.exe). */
int32_t blood_shell_win32_shell_registry(
    uint32_t action,
    const uint8_t *path,
    uint64_t path_len,
    uint64_t *out_token,
    uint64_t *out_len
);

#ifdef __cplusplus
}
#endif

#endif
