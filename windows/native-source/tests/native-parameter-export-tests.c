#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include "../options.h"

static CX_OPTIONS cli, json, defaults, invalid, projected;

static int read_fixture(const WCHAR *name, char *bytes, int cap) {
    int n;
    FILE *input = NULL;
    if (_wfopen_s(&input, name, L"rb") != 0 || !input) return 0;
    n = (int)fread(bytes, 1, (size_t)cap - 1, input);
    if (fgetc(input) != EOF) n = 0;
    fclose(input);
    bytes[n] = 0;
    return n;
}

static BOOL expected(const CX_OPTIONS *o) {
    return o->dataDirSet && lstrcmpW(o->dataDir, L"C:\\Owned-T22-261129\\资料 O'Neil\\") == 0
        && o->panelEnabledSet && o->panelEnabled
        && o->panelCollapsedSet && !o->panelCollapsed
        && o->panelTopSet && o->panelTop == 29
        && o->panelRightSet && o->panelRight == 41
        && o->panelWidthSet && o->panelWidth == 573
        && o->panelThemeSet && lstrcmpW(o->panelTheme, L"blue") == 0;
}

// Fixed non-secret values from the synthetic provider HTTP response.
static BOOL preset_expected(const CX_OPTIONS *o) {
    return o->dataDirSet && lstrcmpW(o->dataDir, L"C:\\资料\\设备 O'Connor\\") == 0
        && o->panelEnabledSet && !o->panelEnabled
        && o->panelCollapsedSet && o->panelCollapsed
        && o->panelTopSet && o->panelTop == 0
        && o->panelRightSet && o->panelRight == 10000
        && o->panelWidthSet && o->panelWidth == 800
        && o->panelThemeSet && lstrcmpW(o->panelTheme, L"blue") == 0;
}

static BOOL panel_handoff(const CX_OPTIONS *o) {
    char merged[2048], wrapped[2100];
    WCHAR msg[128];
    DWORD written;
    static const char custom[] = "{\"common.settings.windows-panel-width\":777}";
    if (!cx_options_merge_ordinary_browser_settings(o, "{}", 2, custom, (DWORD)sizeof(custom) - 1,
        merged, ARRAYSIZE(merged), &written, msg, ARRAYSIZE(msg))) return FALSE;
    if (sprintf_s(wrapped, sizeof(wrapped), "{\"settings\":%s}", merged) < 0) return FALSE;
    cx_options_init(&projected);
    return cx_options_apply_json_utf8(&projected, wrapped, (int)strlen(wrapped), msg, ARRAYSIZE(msg))
        && projected.panelEnabledSet && projected.panelEnabled
        && projected.panelCollapsedSet && !projected.panelCollapsed
        && projected.panelTopSet && projected.panelTop == 29
        && projected.panelRightSet && projected.panelRight == 41
        && projected.panelWidthSet && projected.panelWidth == 777
        && projected.panelThemeSet && lstrcmpW(projected.panelTheme, L"blue") == 0
        && !projected.extensionEnabledSet && !projected.answerThreadsSet
        && !projected.dataDirSet && projected.sharedSettingsLength == 0;
}

static BOOL ordinary_preferences_match(const char *settings, BOOL extension, int threads, BOOL cache) {
    char wrapped[2100]; WCHAR error[128];
    if (sprintf_s(wrapped, sizeof(wrapped), "{\"settings\":%s}", settings) < 0) return FALSE;
    cx_options_init(&projected);
    return cx_options_apply_json_utf8(&projected, wrapped, (int)strlen(wrapped), error, ARRAYSIZE(error))
        && projected.extensionEnabledSet && projected.extensionEnabled == extension
        && projected.answerThreadsSet && projected.answerThreads == threads
        && strstr(projected.sharedSettingsJson, "\"cx.new.study.enableAnswer\":false")
        && strstr(projected.sharedSettingsJson, "\"cx.new.study.enableAIFallbackAnswer\":false")
        && strstr(projected.sharedSettingsJson, "\"cx.new.study.useAsyncTikuSearch\":false")
        && strstr(projected.sharedSettingsJson, "\"cx.new.study.aiFallbackFailureAction\":\"skip\"")
        && strstr(projected.sharedSettingsJson, cache ? "\"cx.new.study.enableLocalQuestionCache\":true"
            : "\"cx.new.study.enableLocalQuestionCache\":false");
}

static BOOL ordinary_preferences_handoff(void) {
    static CX_OPTIONS extended;
    static const char runtime[] = "{\"dataDir\":\".data\",\"settings\":{"
        "\"common.settings.extension-enabled\":false,\"common.settings.windows-answer-threads\":2,"
        "\"cx.new.study.enableAnswer\":false,\"cx.new.study.enableAIFallbackAnswer\":false,"
        "\"cx.new.study.useAsyncTikuSearch\":false,\"cx.new.study.aiFallbackFailureAction\":\"skip\","
        "\"cx.new.study.enableLocalQuestionCache\":false}}";
    static const char session[] = "{\"common.settings.extension-enabled\":true,"
        "\"common.settings.windows-answer-threads\":3,\"cx.new.study.enableLocalQuestionCache\":true}";
    char base[1024], merged[2048]; WCHAR error[128]; DWORD written; int baseLength;
    cx_options_init(&extended);
    if (!cx_options_apply_json_utf8(&extended, runtime, (int)sizeof(runtime) - 1, error, ARRAYSIZE(error))
        || !cx_options_finalize(&extended, error, ARRAYSIZE(error))
        || !cx_options_ordinary_export_config_ok(&extended)) return FALSE;
    // The caller's generic settings are already in the base. Make typed base
    // values differ so the fixed projection's precedence is also observable.
    baseLength = sprintf_s(base, sizeof(base), "{%s,\"common.settings.extension-enabled\":true,"
        "\"common.settings.windows-answer-threads\":4}", extended.sharedSettingsJson);
    return baseLength > 0
        && cx_options_merge_ordinary_browser_settings(&extended, base, (DWORD)baseLength, "{}", 2,
            merged, ARRAYSIZE(merged), &written, error, ARRAYSIZE(error))
        && ordinary_preferences_match(merged, FALSE, 2, FALSE)
        && cx_options_merge_ordinary_browser_settings(&extended, base, (DWORD)baseLength, session, (DWORD)sizeof(session) - 1,
            merged, ARRAYSIZE(merged), &written, error, ARRAYSIZE(error))
        && ordinary_preferences_match(merged, TRUE, 3, TRUE);
}

int wmain(int argc, WCHAR **argv) {
    char cliBytes[8192], jsonBytes[8192];
    WCHAR command[8192], error[256], defaultExe[CX_OPTIONS_PATH_CAP];
    WCHAR *filename, *savedFlag;
    DWORD pathLength;
    WCHAR **args;
    int count, len;
    BOOL ok;
    BOOL preset = argc == 4 && lstrcmpW(argv[3], L"--ordinary-preset") == 0;
    BOOL (*matches)(const CX_OPTIONS *) = preset ? preset_expected : expected;
    static const char incompatibleConfig[] =
        "{\"settings\":{\"common.settings.tiku-adapter.script-activation-token\":\"fixture-rejected\"}}";
    static const char badJson[] = "{\"settings\":{\"common.settings.windows-panel-width\":801}}";
    static WCHAR *badArgs[] = { L"--panel-width", L"801" };
    static WCHAR *unknownArgs[] = { L"--owned-fixture-unknown" };
    if ((argc != 3 && !preset) || !read_fixture(argv[1], cliBytes, (int)sizeof(cliBytes))) return 2;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cliBytes, -1, command, ARRAYSIZE(command))) return 3;
    args = CommandLineToArgvW(command, &count);
    if (!args) return 4;
    // argv[0] is data as well. No exported text is ever passed to a process launcher.
    if (count != 13 || lstrcmpW(args[0], L"C:\\普通窗口\\chaoxing_plus.exe")) {
        LocalFree(args);
        return 5;
    }
    if (!cx_options_is_ordinary_export_cli(count - 1, args + 1)
        || cx_options_is_ordinary_export_cli(count - 2, args + 1)
        || cx_options_is_ordinary_export_cli(1, unknownArgs)) {
        LocalFree(args);
        return 11;
    }
    savedFlag = args[3];
    args[3] = L"--owned-fixture-unknown";
    ok = !cx_options_is_ordinary_export_cli(count - 1, args + 1);
    args[3] = savedFlag;
    if (!ok) { LocalFree(args); return 13; }
    cx_options_init(&cli);
    ok = cx_options_parse_cli(&cli, count - 1, args + 1, error, ARRAYSIZE(error));
    LocalFree(args);
    if (!ok || !cx_options_finalize(&cli, error, ARRAYSIZE(error)) || !matches(&cli)) return 6;
    cx_options_init(&json);
    len = read_fixture(argv[2], jsonBytes, (int)sizeof(jsonBytes));
    if (!len || !cx_options_apply_json_utf8(&json, jsonBytes, len, error, ARRAYSIZE(error))
        || !cx_options_finalize(&json, error, ARRAYSIZE(error)) || !matches(&json)) return 7;
    cx_options_init(&invalid);
    if (cx_options_parse_cli(&invalid, ARRAYSIZE(badArgs), badArgs, error, ARRAYSIZE(error))) return 8;
    cx_options_init(&invalid);
    if (cx_options_apply_json_utf8(&invalid, badJson, (int)sizeof(badJson) - 1, error, ARRAYSIZE(error))
        && cx_options_finalize(&invalid, error, ARRAYSIZE(error))) return 9;
    cx_options_init(&invalid);
    if (cx_options_parse_cli(&invalid, ARRAYSIZE(unknownArgs), unknownArgs, error, ARRAYSIZE(error))) return 10;
    // Resolve the normal same-directory JSON without creating or invoking an EXE.
    pathLength = GetFullPathNameW(argv[2], ARRAYSIZE(defaultExe), defaultExe, &filename);
    if (!pathLength || pathLength >= ARRAYSIZE(defaultExe) || !filename
        || lstrcmpiW(filename, L"chaoxing-plus.json") != 0
        || (size_t)(filename - defaultExe) + ARRAYSIZE(L"chaoxing_plus.exe") > ARRAYSIZE(defaultExe)) return 14;
    lstrcpyW(filename, L"chaoxing_plus.exe");
    cx_options_init(&defaults);
    if (!cx_options_load_default(&defaults, defaultExe, error, ARRAYSIZE(error))
        || !cx_options_finalize(&defaults, error, ARRAYSIZE(error)) || !matches(&defaults)) return 15;
    if (preset) {
        if (!cx_options_ordinary_export_config_ok(&cli) || !cx_options_ordinary_export_config_ok(&defaults)) return 16;
        puts("WIN32_ORDINARY_PRESET_OK provider-derived CLI/JSON agree in all seven fields; only the parser executed.");
        return 0;
    }
    if (!panel_handoff(&cli) || !panel_handoff(&json) || !panel_handoff(&defaults)) return 12;
    if (!ordinary_preferences_handoff()) {
        fputs("ORDINARY_BROWSER_PREFERENCES_FAILED typed options or shared/session precedence were not preserved.\n", stderr);
        return 19;
    }
    if (!cx_options_ordinary_export_config_ok(&cli) || !cx_options_ordinary_export_config_ok(&defaults)) return 16;
    cx_options_init(&invalid);
    if (!cx_options_apply_json_utf8(&invalid, incompatibleConfig, (int)sizeof(incompatibleConfig) - 1,
        error, ARRAYSIZE(error)) || cx_options_ordinary_export_config_ok(&invalid)) return 17;
    cx_options_init(&invalid);
    invalid.silentScenario = TRUE;
    if (cx_options_ordinary_export_config_ok(&invalid)) return 18;
    cx_options_init(&invalid);
    invalid.debugMode = TRUE;
    if (cx_options_ordinary_export_config_ok(&invalid)) return 20;
    puts("ORDINARY_CONFIG_SCOPE_OK exported CLI does not admit background/activation defaults.");

    puts("HOME_EXPORT_SCOPE_OK exact CLI is ordinary; incomplete/unknown argv are not; default JSON resolves beside the host; six panel settings reach the browser layer and session width wins.");
    puts("ORDINARY_BROWSER_PREFERENCES_OK legacy omissions, two typed options, five shared study settings, and session precedence.");
    puts("WIN32_NATIVE_EXPORT_OK CLI/JSON agree in all seven fields; Unicode, apostrophe and trailing backslash preserved.");
    puts("INVALID_EXPORT_REJECTED width 801 in CLI/JSON, unknown CLI flag; parsed as data, no generated command executed.");
    return 0;
}
