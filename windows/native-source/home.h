#ifndef CX_NATIVE_HOME_H
#define CX_NATIVE_HOME_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "options.h"
#include "owned-script-authority.h"

#define CX_HOME_DEFAULT_URL L"https://tiku.zelly.cn/"
#define CX_HOME_EXTENSION_PATH_CAP CX_OPTIONS_PATH_CAP
#define CX_HOME_ADAPTER_URL_CAP CX_OPTIONS_PATH_CAP
#define CX_HOME_API_KEY_CAP 4096
#define CX_HOME_SETTINGS_CAP 8192
#define CX_HOME_SCRIPT_IDENTITY_CAP 128

typedef struct CX_HOME_CONFIG {
    WCHAR adapterBaseUrl[CX_HOME_ADAPTER_URL_CAP];
    WCHAR apiKey[CX_HOME_API_KEY_CAP];
    WCHAR scriptIdentity[CX_HOME_SCRIPT_IDENTITY_CAP];
    CX_OWNED_RUN_GRANT verifiedExam; /* only a successful exchange can set this; not serialized */
    WCHAR settingsJson[CX_HOME_SETTINGS_CAP];
    WCHAR diagnosticScriptInput[CX_HOME_ADAPTER_URL_CAP]; /* in memory only */
    BOOL examTestPage; /* local startup UI state, never serialized */
    BOOL autoStartExam;
    BOOL debugNoticeShown; /* avoids a duplicate modal after a script denial */
} CX_HOME_CONFIG;

typedef BOOL (*CX_HOME_EXAM_RUN)(CX_OPTIONS *options, WCHAR *error, DWORD errorCap);

/* Plain Windows open of one explicitly selected file. Never scans for a replacement. */
BOOL cx_open_local_client_file(HWND owner, const WCHAR *path, WCHAR *error, DWORD errorCap);

void cx_home_config_init(CX_HOME_CONFIG *config);
BOOL cx_home_config_apply_options(CX_HOME_CONFIG *config, const CX_OPTIONS *options,
    WCHAR *error, DWORD errorCap);
/* Non-consuming activation preflight for a silent script launch before any
   client process is created. Returns TRUE when no script ticket is present. */
BOOL cx_home_config_preflight_script(const CX_OPTIONS *options, WCHAR *error, DWORD errorCap);
BOOL cx_home_config_apply_diagnostic_options(CX_HOME_CONFIG *config, const CX_OPTIONS *options);
void cx_home_config_clear(CX_HOME_CONFIG *config);
BOOL cx_home_config_apply_session(const CX_HOME_CONFIG *config, CX_OPTIONS *options,
    WCHAR *error, DWORD errorCap);
/* Redeem a script URL/compact PowerShell input without creating any window.
   On failure config is unchanged; the caller must not fall back to a local run. */
BOOL cx_home_config_resolve_script(CX_HOME_CONFIG *config, const WCHAR *input,
    WCHAR *error, DWORD errorCap);

/* A NULL examRun opens only the script address diagnostics window. */
BOOL cx_home_run(CX_OPTIONS *options, CX_HOME_CONFIG *config,
                 CX_HOME_EXAM_RUN examRun, WCHAR *error, DWORD errorCap);

#endif
