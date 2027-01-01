#ifndef CX_NATIVE_AUX_DEVICE_SN_H
#define CX_NATIVE_AUX_DEVICE_SN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Normalize and validate a CH552 chip unique ID (8 uppercase hex chars,
 * rejecting 00000000 / FFFFFFFF). Pure Win32, zero CRT dependencies. */
BOOL cx_aux_device_sn_normalize_a(const char *raw, char out[9]);
BOOL cx_aux_device_sn_normalize_w(const WCHAR *raw, WCHAR out[9]);

/* Extract a validated 8-hex CH552 chip SN from a Windows HID/PnP device path
 * containing VID_1209 and PID_C55D. */
BOOL cx_aux_device_sn_extract_from_path_w(const WCHAR *path, WCHAR out[9]);

/* Called as the VERY FIRST step of WinMain() before console/CLI/network work:
 * 1) Queries live connected HID devices (VID_1209&PID_C55D) via dynamically
 *    loaded setupapi.dll + hid.dll.
 * 2) Falls back to CXPLUS_AUX_DEVICE_SN / TIKU_AUX_DEVICE_SN environment vars.
 * Stores the captured SN in process-wide memory so immediate unplugging or
 * subsequent UAC elevation never loses it. */
void cx_aux_device_sn_capture_first_step(void);

/* Adopt a validated SN from CLI (--aux-device-sn) or bootstrap JSON
 * (common.settings.tiku-adapter.aux-device-sn) if not already captured. */
void cx_aux_device_sn_adopt_w(const WCHAR *candidate);
void cx_aux_device_sn_adopt_a(const char *candidate);

/* Read captured 8-hex CH552 chip SN. Returns TRUE if present. */
BOOL cx_aux_device_sn_get_a(char out[9]);
BOOL cx_aux_device_sn_get_w(WCHAR out[9]);

/* Test helper: reset process-global captured SN state. */
void cx_aux_device_sn_reset_for_test(void);

#endif /* CX_NATIVE_AUX_DEVICE_SN_H */
