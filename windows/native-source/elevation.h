#ifndef CX_NATIVE_ELEVATION_H
#define CX_NATIVE_ELEVATION_H

#include <windows.h>

BOOL cx_elevation_query(BOOL *elevated);
BOOL cx_elevation_can_restart(DWORD launchError, BOOL noElevate, BOOL restarted);
/* A NULL client preserves ordinary startup selection for an early restart. */
BOOL cx_elevation_parameters(int argc, WCHAR *const *argv, const WCHAR *client,
                             WCHAR *out, DWORD capacity);
BOOL cx_elevation_parameters_with_bootstrap_pipe(int argc, WCHAR *const *argv,
                             const WCHAR *client, const WCHAR *pipeName,
                             WCHAR *out, DWORD capacity);
BOOL cx_elevation_restart(const WCHAR *executable, int argc, WCHAR *const *argv,
                          const WCHAR *client, DWORD *exitCode,
                          WCHAR *error, DWORD errorCap);
BOOL cx_elevation_restart_with_bootstrap(const WCHAR *executable, int argc,
                          WCHAR *const *argv, const WCHAR *client,
                          const WCHAR *bootstrap, DWORD *exitCode,
                          WCHAR *error, DWORD errorCap);
BOOL cx_elevation_write_bootstrap_pipe(HANDLE pipe, const WCHAR *bootstrap,
                          WCHAR *error, DWORD errorCap);
BOOL cx_elevation_read_bootstrap_pipe(const WCHAR *pipeName, WCHAR *bootstrap,
                          DWORD capacity, WCHAR *error, DWORD errorCap);
/* Preserve a captured CH552 auxiliary device SN (8 uppercase hex) across
 * UAC ShellExecuteExW("runas") restarts (which drop custom env vars). */
void cx_elevation_set_aux_device_sn(const WCHAR *sn);

#endif
