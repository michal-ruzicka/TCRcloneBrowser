#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#define _CRTDBG_MAP_ALLOC
#include <stdlib.h>
#include <crtdbg.h>
#else
#include <stdlib.h>
#endif
#include <stdio.h>
#include <wchar.h>
#include <string.h>
#include "config.h"
#include "log.h"
#include "fsplugin.h"

static int g_tests_run    = 0;
static int g_tests_failed = 0;

#define EXPECT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        printf("[FAIL] %s:%d: %s\n", __FUNCTION__, __LINE__, (msg)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define EXPECT_WSTR_EQ(actual, expected, msg) do { \
    g_tests_run++; \
    if (_wcsicmp((actual), (expected)) != 0) { \
        printf("[FAIL] %s:%d: %s (expected '%ls', got '%ls')\n", \
               __FUNCTION__, __LINE__, (msg), (expected), (actual)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

/* Helper: writes an ASCII/UTF-8 text file to disk */
static BOOL write_text_file(const WCHAR* path, const char* content) {
    HANDLE hFile = CreateFileW(
        path,
        GENERIC_WRITE,
        FILE_SHARE_READ,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (hFile == INVALID_HANDLE_VALUE) return FALSE;

    DWORD len = (DWORD)strlen(content);
    DWORD written = 0;
    BOOL ok = WriteFile(hFile, content, len, &written, NULL);
    CloseHandle(hFile);
    return ok && (written == len);
}

/* Helper: creates a unique temporary directory for isolated tests */
static BOOL make_temp_dir(const WCHAR* prefix, WCHAR* out_dir, size_t capacity) {
    WCHAR base_temp[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, base_temp);
    swprintf_s(out_dir, capacity, L"%ls%ls_%lu", base_temp, prefix, GetCurrentProcessId());
    CreateDirectoryW(out_dir, NULL);
    return TRUE;
}

/* Helper: reads the current value of an environment variable into a heap string (or NULL) */
static WCHAR* dup_env(const WCHAR* name) {
    DWORD need = GetEnvironmentVariableW(name, NULL, 0);
    WCHAR* buf = (need > 0) ? (WCHAR*)malloc(need * sizeof(WCHAR)) : NULL;
    if (buf && GetEnvironmentVariableW(name, buf, need) >= need) {
        free(buf);
        buf = NULL;
    }
    return buf;
}

/* Points %APPDATA% at `appdata_dir` and returns its GHISLER subdirectory in `out_user_dir` */
static void use_temp_appdata(const WCHAR* appdata_dir, WCHAR* out_user_dir, size_t capacity) {
    SetEnvironmentVariableW(L"APPDATA", appdata_dir);
    swprintf_s(out_user_dir, capacity, L"%ls\\%ls", appdata_dir, CONFIG_USER_SUBDIR);
    CreateDirectoryW(out_user_dir, NULL);
}

/* Test 1: Directory normalization; FsSetDefaultParams does not move the per-user INI */
static void test_plugin_dir_and_default_params(void) {
    config_set_plugin_dir(L"  \"C:\\TotalCmd\\plugins\\wfx\\rclone\\\"  ");
    EXPECT_WSTR_EQ(config_get_plugin_dir(), L"C:\\TotalCmd\\plugins\\wfx\\rclone", "Trim and strip trailing backslash");

    config_set_plugin_dir(L"C:\\");
    EXPECT_WSTR_EQ(config_get_plugin_dir(), L"C:\\", "Preserve drive root backslash");

    WCHAR saved_appdata[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"APPDATA", saved_appdata, MAX_PATH);
    SetEnvironmentVariableW(L"APPDATA", L"C:\\Users\\TestUser\\AppData\\Roaming\\");
    WCHAR user_ini[MAX_PATH] = {0};
    EXPECT_TRUE(config_get_user_ini_path(user_ini, MAX_PATH), "Per-user INI path is built from %APPDATA%");
    EXPECT_WSTR_EQ(user_ini, L"C:\\Users\\TestUser\\AppData\\Roaming\\GHISLER\\TCRcloneBrowser.ini",
                   "Per-user INI lives in Total Commander's settings folder");

    FsDefaultParamStruct dps;
    memset(&dps, 0, sizeof(dps));
    dps.size = sizeof(dps);
    strncpy_s(dps.DefaultIniName, sizeof(dps.DefaultIniName), "D:\\Elsewhere\\fsplugin.ini", _TRUNCATE);
    FsSetDefaultParams(&dps);
    EXPECT_TRUE(config_get_user_ini_path(user_ini, MAX_PATH), "Per-user INI path still available");
    EXPECT_WSTR_EQ(user_ini, L"C:\\Users\\TestUser\\AppData\\Roaming\\GHISLER\\TCRcloneBrowser.ini",
                   "DefaultIniName does not move the per-user INI");

    SetEnvironmentVariableW(L"APPDATA", NULL);
    EXPECT_TRUE(!config_get_user_ini_path(user_ini, MAX_PATH) && user_ini[0] == L'\0',
                "No per-user INI path without %APPDATA%");
    SetEnvironmentVariableW(L"APPDATA", L"Roaming");
    EXPECT_TRUE(!config_get_user_ini_path(user_ini, MAX_PATH), "A relative %APPDATA% is not used");
    SetEnvironmentVariableW(L"APPDATA", saved_appdata);
}

/* Test 2: INI path resolution (per-user %APPDATA%\GHISLER over the plugin directory) */
static void test_ini_path_resolution_priority(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, appdata_dir[MAX_PATH] = {0}, user_dir[MAX_PATH] = {0};
    WCHAR saved_appdata[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"APPDATA", saved_appdata, MAX_PATH);
    make_temp_dir(L"rclone_test_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_test_appdata", appdata_dir, MAX_PATH);
    use_temp_appdata(appdata_dir, user_dir, MAX_PATH);

    WCHAR plugin_ini[MAX_PATH] = {0};
    WCHAR user_ini[MAX_PATH]   = {0};
    swprintf_s(plugin_ini, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(user_ini, MAX_PATH, L"%ls\\%ls", user_dir, CONFIG_INI_FILENAME);

    DeleteFileW(plugin_ini);
    DeleteFileW(user_ini);

    config_set_plugin_dir(plugin_dir);

    /* Case A: Neither exists -> returns FALSE and does not create any file on disk */
    WCHAR resolved[MAX_PATH] = {0};
    BOOL ok = config_resolve_ini_path(resolved, MAX_PATH);
    EXPECT_TRUE(!ok, "Should return FALSE when no INI file exists");
    EXPECT_WSTR_EQ(resolved, plugin_ini, "Candidate path points to <plugin_dir>\\TCRcloneBrowser.ini");
    EXPECT_TRUE(GetFileAttributesW(plugin_ini) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(user_ini) == INVALID_FILE_ATTRIBUTES,
                "No INI file is auto-created when missing");

    /* Case B: Only the shipped INI in the plugin directory exists -> it is used */
    write_text_file(plugin_ini, "[Settings]\r\nRclonePath=rclone.exe\r\n");
    ok = config_resolve_ini_path(resolved, MAX_PATH);
    EXPECT_TRUE(ok, "Should resolve the plugin-directory INI when there is no per-user INI");
    EXPECT_WSTR_EQ(resolved, plugin_ini, "Resolved path is the plugin-directory INI");

    /* Case C: Both exist -> the per-user INI takes precedence */
    write_text_file(user_ini, "[Settings]\r\nRclonePath=rclone.exe\r\n");
    ok = config_resolve_ini_path(resolved, MAX_PATH);
    EXPECT_TRUE(ok, "Should resolve the per-user INI when present");
    EXPECT_WSTR_EQ(resolved, user_ini, "Per-user INI must take precedence over the plugin directory");

    /* Case D: Only the per-user INI exists -> it is used */
    DeleteFileW(plugin_ini);
    ok = config_resolve_ini_path(resolved, MAX_PATH);
    EXPECT_TRUE(ok, "Should resolve the per-user INI alone");
    EXPECT_WSTR_EQ(resolved, user_ini, "Resolved path is the per-user INI");

    /* Case E: %APPDATA% not set -> only the plugin directory is consulted */
    write_text_file(plugin_ini, "[Settings]\r\nRclonePath=rclone.exe\r\n");
    SetEnvironmentVariableW(L"APPDATA", NULL);
    ok = config_resolve_ini_path(resolved, MAX_PATH);
    EXPECT_TRUE(ok, "Should resolve the plugin-directory INI without %APPDATA%");
    EXPECT_WSTR_EQ(resolved, plugin_ini, "Resolved path is the plugin-directory INI without %APPDATA%");

    SetEnvironmentVariableW(L"APPDATA", saved_appdata);
    DeleteFileW(plugin_ini);
    DeleteFileW(user_ini);
    RemoveDirectoryW(user_dir);
    RemoveDirectoryW(appdata_dir);
    RemoveDirectoryW(plugin_dir);
}

/* Test 3: Rclone executable resolution priority */
static void test_rclone_binary_resolution(void) {
    WCHAR plugin_dir[MAX_PATH] = {0};
    WCHAR custom_dir[MAX_PATH] = {0};
    make_temp_dir(L"rclone_bin_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_bin_cust", custom_dir, MAX_PATH);

    WCHAR ini_path[MAX_PATH]       = {0};
    WCHAR local_rclone[MAX_PATH]   = {0};
    WCHAR custom_rclone[MAX_PATH]  = {0};
    WCHAR tools_dir[MAX_PATH]      = {0};
    WCHAR tools_rclone[MAX_PATH]   = {0};
    WCHAR bare_rclone[MAX_PATH]    = {0};
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(local_rclone, MAX_PATH, L"%ls\\rclone.exe", plugin_dir);
    swprintf_s(custom_rclone, MAX_PATH, L"%ls\\my_rclone.exe", custom_dir);
    swprintf_s(tools_dir, MAX_PATH, L"%ls\\tools", plugin_dir);
    swprintf_s(tools_rclone, MAX_PATH, L"%ls\\rclone.exe", tools_dir);
    swprintf_s(bare_rclone, MAX_PATH, L"%ls\\rclone-custom.exe", plugin_dir);

    /* Create dummy binaries */
    write_text_file(local_rclone, "MZ_DUMMY_LOCAL");
    write_text_file(custom_rclone, "MZ_DUMMY_CUSTOM");
    CreateDirectoryW(tools_dir, NULL);
    write_text_file(tools_rclone, "MZ_DUMMY_TOOLS");
    write_text_file(bare_rclone, "MZ_DUMMY_BARE");

    config_set_plugin_dir(plugin_dir);
    WCHAR* old_path = dup_env(L"PATH");
    SetEnvironmentVariableW(L"PATH", L"C:\\no_such_dir_rclone_bin"); /* Only the plugin folder counts */

    /* Priority 1: Explicit custom path in [Settings] RclonePath */
    char ini_content[2048];
    snprintf(ini_content, sizeof(ini_content),
             "[Settings]\r\nRclonePath=\"%ls\"\r\n", custom_rclone);
    write_text_file(ini_path, ini_content);

    WCHAR resolved_bin[MAX_PATH] = {0};
    WCHAR error[CONFIG_ERROR_CHARS] = {0};
    BOOL ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
    EXPECT_TRUE(ok && error[0] == L'\0', "Custom RclonePath should resolve without an error");
    EXPECT_WSTR_EQ(resolved_bin, custom_rclone, "Explicit RclonePath takes highest priority");

    /* Without RclonePath (missing or empty) -> <plugin_dir>\rclone.exe */
    static const char* const unset[] = {"[Settings]\r\n", "[Settings]\r\nRclonePath=\r\n",
                                        "[Settings]\r\nRclonePath=rclone.exe\r\n"};
    for (size_t i = 0; i < _countof(unset); ++i) {
        write_text_file(ini_path, unset[i]);
        ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
        EXPECT_TRUE(ok, "Local plugin_dir rclone.exe should resolve");
        EXPECT_WSTR_EQ(resolved_bin, local_rclone, "Should pick <plugin_dir>\\rclone.exe");
    }

    /* A relative path is taken from the plugin folder; a bare name gets ".exe" there as in PATH */
    write_text_file(ini_path, "[Settings]\r\nRclonePath=tools\\rclone.exe\r\n");
    ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
    EXPECT_TRUE(ok, "Relative RclonePath resolves against the plugin folder");
    EXPECT_WSTR_EQ(resolved_bin, tools_rclone, "Relative RclonePath -> <plugin_dir>\\tools\\rclone.exe");
    write_text_file(ini_path, "[Settings]\r\nRclonePath=rclone-custom\r\n");
    ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
    EXPECT_TRUE(ok, "Bare RclonePath without extension resolves in the plugin folder");
    EXPECT_WSTR_EQ(resolved_bin, bare_rclone, "Bare RclonePath -> <plugin_dir>\\rclone-custom.exe");

    /* A configured binary that is missing never falls back to <plugin_dir>\rclone.exe */
    static const struct {
        const char* ini;
        const WCHAR* in_error;
        const char* msg;
    } missing[] = {
        {"[Settings]\r\nRclonePath=C:\\no_such_dir_rclone_bin\\rclone.exe\r\n",
         L"RclonePath=C:\\no_such_dir_rclone_bin\\rclone.exe", "Missing absolute RclonePath fails"},
        {"[Settings]\r\nRclonePath=\"C:\\no such dir\\rclone.exe\"\r\n",
         L"does not exist or is not a file", "Missing quoted RclonePath fails"},
        {"[Settings]\r\nRclonePath=tools\\no_rclone.exe\r\n",
         L"\\tools\\no_rclone.exe", "Missing relative RclonePath fails and names the resolved path"},
        {"[Settings]\r\nRclonePath=tools\r\n", L"RclonePath=tools", "A folder is not a binary"},
        {"[Settings]\r\nRclonePath=tools\\\r\n", L"is not a file", "A folder path is not a binary"},
        {"[Settings]\r\nRclonePath=rclone-old\r\n", L"neither in the plugin folder nor in PATH",
         "Missing bare RclonePath fails"},
    };
    for (size_t i = 0; i < _countof(missing); ++i) {
        write_text_file(ini_path, missing[i].ini);
        ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
        EXPECT_TRUE(!ok && wcscmp(resolved_bin, L"rclone.exe") == 0, missing[i].msg);
        EXPECT_TRUE(wcsstr(error, missing[i].in_error) != NULL && wcsstr(error, ini_path) != NULL,
                    "The error names the setting, the path tried and the INI file");
    }
    ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, NULL, 0);
    EXPECT_TRUE(!ok, "The error buffer is optional");

    /* Nothing configured and nothing found: the default message */
    DeleteFileW(local_rclone);
    write_text_file(ini_path, "[Settings]\r\n");
    ok = config_resolve_rclone_path(ini_path, resolved_bin, MAX_PATH, error, _countof(error));
    EXPECT_TRUE(!ok && wcscmp(resolved_bin, L"rclone.exe") == 0, "No rclone.exe anywhere -> bare name");
    EXPECT_TRUE(wcsstr(error, L"rclone.exe not found") != NULL, "Default error message when nothing is found");

    SetEnvironmentVariableW(L"PATH", old_path);
    free(old_path);
    DeleteFileW(custom_rclone);
    DeleteFileW(tools_rclone);
    DeleteFileW(bare_rclone);
    RemoveDirectoryW(tools_dir);
    DeleteFileW(ini_path);
    RemoveDirectoryW(plugin_dir);
    RemoveDirectoryW(custom_dir);
}

/* Helper: writes raw bytes (may contain NULs) to disk */
static BOOL write_bytes(const WCHAR* path, const void* data, DWORD len) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD written = 0;
    BOOL ok = WriteFile(h, data, len, &written, NULL) && written == len;
    CloseHandle(h);
    return ok;
}

/* Helper: writes `text` as UTF-8 (optionally with BOM) or UTF-16 LE/BE with BOM */
typedef enum { ENC_UTF8, ENC_UTF8_BOM, ENC_UTF16LE, ENC_UTF16BE } TestEncoding;

static BOOL write_encoded(const WCHAR* path, const WCHAR* text, TestEncoding enc) {
    static unsigned char buf[16384];
    size_t len = 0, n = wcslen(text);
    if (enc == ENC_UTF8 || enc == ENC_UTF8_BOM) {
        if (enc == ENC_UTF8_BOM) { buf[0] = 0xEF; buf[1] = 0xBB; buf[2] = 0xBF; len = 3; }
        int m = WideCharToMultiByte(CP_UTF8, 0, text, (int)n, (char*)buf + len, (int)(sizeof(buf) - len), NULL, NULL);
        if (m <= 0) return FALSE;
        len += (size_t)m;
    } else {
        if (2 * (n + 1) > sizeof(buf)) return FALSE;
        BOOL be = (enc == ENC_UTF16BE);
        buf[0] = be ? 0xFE : 0xFF; buf[1] = be ? 0xFF : 0xFE; len = 2;
        for (size_t i = 0; i < n; ++i) {
            unsigned char hi = (unsigned char)(text[i] >> 8), lo = (unsigned char)(text[i] & 0xFF);
            buf[len++] = be ? hi : lo;
            buf[len++] = be ? lo : hi;
        }
    }
    return write_bytes(path, buf, (DWORD)len);
}

/* Test 5: INI encodings (UTF-8 default, BOMs, ANSI fallback) and the line syntax of the own reader */
static void test_ini_encodings_and_syntax(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, tools_dir[MAX_PATH] = {0};
    WCHAR ini_path[MAX_PATH] = {0}, custom_rclone[MAX_PATH] = {0}, conf[MAX_PATH] = {0};
    make_temp_dir(L"rclone_enc_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_enc_N\u00e1stroje_\u65e5\u672c", tools_dir, MAX_PATH);
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(custom_rclone, MAX_PATH, L"%ls\\rclone.exe", tools_dir);
    swprintf_s(conf, MAX_PATH, L"%ls\\Z\u00e1lohy.conf", tools_dir);
    write_text_file(custom_rclone, "MZ_DUMMY");
    write_text_file(conf, "[x]\ntype = local\n");
    config_set_plugin_dir(plugin_dir);

    /* Non-ASCII alias, path and RclonePath; LF, CRLF and CR line endings; foreign section ignored */
    static WCHAR body[4096];
    swprintf_s(body, _countof(body),
               L"; \u010de\u0161tina \u65e5\u672c\u8a9e\n"
               L"[settings]\r\n"
               L"  RclonePath = \"%ls\"\n"
               L"RclonePath=C:\\second\\is\\ignored.exe\r"
               L"[Other]\n"
               L"Ignored=D:\\other\n"
               L"[CONFIGS]\r\n"
               L"Z\u00e1lohy=%ls\r\n"
               L"\u65e5\u672c = \"%ls\"\n"
               L"NoNewlineAtEnd=%ls",
               custom_rclone, conf, conf, conf);

    PluginConfig cfg; /* One instance per test: /analyze (C6262) caps a frame at 16 KB */
    const TestEncoding encodings[] = {ENC_UTF8, ENC_UTF8_BOM, ENC_UTF16LE, ENC_UTF16BE};
    for (size_t i = 0; i < _countof(encodings); ++i) {
        EXPECT_TRUE(write_encoded(ini_path, body, encodings[i]), "Write encoded INI");
        EXPECT_TRUE(config_load_from_file(ini_path, &cfg), "Encoded INI loads");
        EXPECT_TRUE(cfg.config_count == 3, "Three configurations, the [Other] section is not mixed in");
        static const WCHAR* const aliases[] = {L"Z\u00e1lohy", L"\u65e5\u672c", L"NoNewlineAtEnd"};
        for (size_t k = 0; k < _countof(aliases); ++k) {
            const RcloneConfigEntry* e = config_find(&cfg, aliases[k]);
            EXPECT_TRUE(e != NULL && e->settings_error[0] == L'\0', "Non-ASCII alias found, usable");
            EXPECT_WSTR_EQ(e->path, conf, "Non-ASCII path decoded (quoted, last line without a line break)");
        }
        EXPECT_WSTR_EQ(cfg.rclone_path, custom_rclone, "First non-ASCII RclonePath in [Settings] is used");
        config_free(&cfg);
    }

    /* A BOM-less file that is not valid UTF-8 is read in the ANSI code page */
    const char ansi_ini[] = "[Configs]\r\nOld=D:\\Z\xE1lohy.conf\r\n";
    WCHAR expected[64] = {0};
    MultiByteToWideChar(CP_ACP, 0, "Old=D:\\Z\xE1lohy.conf", -1, expected, _countof(expected));
    EXPECT_TRUE(write_bytes(ini_path, ansi_ini, (DWORD)strlen(ansi_ini)), "Write ANSI INI");
    EXPECT_TRUE(config_load_from_file(ini_path, &cfg) && cfg.config_count == 1, "ANSI INI loads");
    EXPECT_TRUE(wcsstr(cfg.configs[0].settings_error, expected) != NULL,
                "Invalid UTF-8 falls back to the ANSI code page (the missing file is named in the error)");
    config_free(&cfg);

    /* A file above CONFIG_MAX_INI_BYTES is not read at all */
    char* huge = (char*)malloc(CONFIG_MAX_INI_BYTES + 1);
    EXPECT_TRUE(huge != NULL, "Allocate oversized INI");
    memset(huge, ';', CONFIG_MAX_INI_BYTES + 1);
    memcpy(huge, "[Configs]\nA=D:\\a\n", 17);
    BOOL written = write_bytes(ini_path, huge, CONFIG_MAX_INI_BYTES + 1);
    free(huge);
    EXPECT_TRUE(written, "Write oversized INI");
    EXPECT_TRUE(!config_load_from_file(ini_path, &cfg) && cfg.config_count == 1 && config_find(&cfg, L"A") == NULL,
                "Oversized INI is refused: only the default configuration");
    config_free(&cfg);

    /* A NUL would cut off what follows it (a PasswordCommand, say) without a word: the file is refused */
    static const char nul_ini[] = "[Configs]\r\nA=D:\\a\r\n\0B=D:\\b\r\n";
    EXPECT_TRUE(write_bytes(ini_path, nul_ini, (DWORD)(sizeof(nul_ini) - 1)), "Write INI with a NUL");
    EXPECT_TRUE(!config_load_from_file(ini_path, &cfg) && config_find(&cfg, L"A") == NULL,
                "An INI holding a NUL is refused: only the default configuration");
    config_free(&cfg);
    static const unsigned char nul_utf16[] = {0xFF, 0xFE, '[', 0, 'C', 0, ']', 0, 0, 0, 'x', 0};
    EXPECT_TRUE(write_bytes(ini_path, (const char*)nul_utf16, (DWORD)sizeof(nul_utf16)), "Write UTF-16 INI with a NUL");
    EXPECT_TRUE(!config_load_from_file(ini_path, &cfg), "...in UTF-16 too");
    config_free(&cfg);

    DeleteFileW(ini_path);
    DeleteFileW(custom_rclone);
    DeleteFileW(conf);
    RemoveDirectoryW(tools_dir);
    RemoveDirectoryW(plugin_dir);
}

/* Test 6: [Settings] RootName and the name FsGetDefRootName reports */
static void test_root_name(void) {
    WCHAR plugin_dir[CONFIG_MAX_PATH] = {0}, ini_path[CONFIG_MAX_PATH] = {0};
    make_temp_dir(L"rclone_root_plug", plugin_dir, CONFIG_MAX_PATH);
    swprintf_s(ini_path, CONFIG_MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    DeleteFileW(ini_path);
    config_set_plugin_dir(plugin_dir);

    PluginConfig cfg;
    char ansi[MAX_PATH];
    EXPECT_TRUE(!config_load(&cfg), "No INI");
    EXPECT_WSTR_EQ(cfg.root_name, CONFIG_DEFAULT_ROOT_NAME, "Default root name without an INI");
    config_free(&cfg);
    FsGetDefRootName(ansi, (int)sizeof(ansi));
    EXPECT_TRUE(strcmp(ansi, "TCRcloneBrowser") == 0, "FsGetDefRootName default without an INI");

    write_text_file(ini_path, "[Settings]\r\nRclonePath=rclone.exe\r\n");
    EXPECT_TRUE(config_load(&cfg), "INI without RootName loads");
    EXPECT_WSTR_EQ(cfg.root_name, CONFIG_DEFAULT_ROOT_NAME, "Default root name without RootName");
    config_free(&cfg);

    /* First RootName in [Settings] wins; a RootName line elsewhere is not the setting */
    write_text_file(ini_path,
                    "[Configs]\r\nRootName=D:\\rclone.conf\r\n"
                    "[settings]\r\n  rootname = \"My Remotes\" \r\nRootName=Second\r\n");
    EXPECT_TRUE(config_load(&cfg), "INI with RootName loads");
    EXPECT_WSTR_EQ(cfg.root_name, L"My Remotes", "Configured root name (trimmed, unquoted)");
    EXPECT_TRUE(cfg.config_count == 1 && config_find(&cfg, L"RootName") != NULL,
                "RootName under [Configs] is an ordinary alias");
    config_free(&cfg);
    FsGetDefRootName(ansi, (int)sizeof(ansi));
    EXPECT_TRUE(strcmp(ansi, "My Remotes") == 0, "FsGetDefRootName reports the configured name");
    char tiny[4];
    FsGetDefRootName(tiny, (int)sizeof(tiny));
    EXPECT_TRUE(strcmp(tiny, "TCR") == 0, "A name longer than maxlen falls back to the (truncated) default");

    /* Invalid or empty names keep the default; so does a first invalid one followed by a valid one */
    const char* invalid[] = {
        "[Settings]\r\nRootName=a\\b\r\n",
        "[Settings]\r\nRootName=a:b\r\n",
        "[Settings]\r\nRootName=..\r\n",
        "[Settings]\r\nRootName=name.\r\n",
        "[Settings]\r\nRootName=\r\n",
        "[Settings]\r\nRootName=bad|name\r\nRootName=Good\r\n",
    };
    for (size_t i = 0; i < _countof(invalid); ++i) {
        write_text_file(ini_path, invalid[i]);
        EXPECT_TRUE(config_load(&cfg), "INI with an invalid RootName loads");
        EXPECT_WSTR_EQ(cfg.root_name, CONFIG_DEFAULT_ROOT_NAME, "Invalid RootName keeps the default");
        config_free(&cfg);
    }

    /* A non-ASCII name: reported as is when the ANSI code page has it, otherwise the default */
    EXPECT_TRUE(write_encoded(ini_path, L"[Settings]\nRootName=Z\u00e1lohy \u65e5\u672c\n", ENC_UTF8), "Write UTF-8 INI");
    EXPECT_TRUE(config_load(&cfg), "UTF-8 INI with RootName loads");
    EXPECT_WSTR_EQ(cfg.root_name, L"Z\u00e1lohy \u65e5\u672c", "Non-ASCII root name decoded");
    config_free(&cfg);
    char expected[MAX_PATH];
    BOOL lossy = FALSE;
    BOOL utf8_acp = (GetACP() == CP_UTF8);
    WideCharToMultiByte(CP_ACP, utf8_acp ? 0 : WC_NO_BEST_FIT_CHARS, L"Z\u00e1lohy \u65e5\u672c", -1,
                        expected, (int)sizeof(expected), NULL, utf8_acp ? NULL : &lossy);
    FsGetDefRootName(ansi, (int)sizeof(ansi));
    EXPECT_TRUE(strcmp(ansi, lossy ? "TCRcloneBrowser" : expected) == 0,
                "Name not representable in the ANSI code page falls back to the default");

    DeleteFileW(ini_path);
    RemoveDirectoryW(plugin_dir);
}

/* Test 5: rclone.exe is searched in %PATH% only - never in the current directory (planting) */
static void test_rclone_lookup_ignores_current_directory(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, path_dir[MAX_PATH] = {0};
    WCHAR cwd_dir[MAX_PATH] = {0}, ini_path[MAX_PATH] = {0};
    WCHAR expected[MAX_PATH] = {0}, expected_custom[MAX_PATH] = {0};
    make_temp_dir(L"rclone_lookup_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_lookup_path", path_dir, MAX_PATH);
    make_temp_dir(L"rclone_lookup_cwd", cwd_dir, MAX_PATH);
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(expected, MAX_PATH, L"%ls\\rclone.exe", path_dir);
    swprintf_s(expected_custom, MAX_PATH, L"%ls\\custom_tool.exe", path_dir);

    WCHAR cwd_rclone[MAX_PATH] = {0};
    swprintf_s(cwd_rclone, MAX_PATH, L"%ls\\rclone.exe", cwd_dir);
    write_text_file(expected, "MZ_PATH");
    write_text_file(expected_custom, "MZ_CUSTOM");
    write_text_file(cwd_rclone, "MZ_PLANTED");
    config_set_plugin_dir(plugin_dir); /* No rclone.exe here: forces the PATH fallback */

    WCHAR* old_path = dup_env(L"PATH");
    WCHAR old_cwd[MAX_PATH] = {0};
    GetCurrentDirectoryW(MAX_PATH, old_cwd);
    SetCurrentDirectoryW(cwd_dir);

    /* Case A: PATH with empty entries, a quoted entry with spaces and a missing directory */
    WCHAR path_value[MAX_PATH * 2] = {0};
    swprintf_s(path_value, _countof(path_value), L";;C:\\no_such_dir_xyz; \"%ls\" ;", path_dir);
    SetEnvironmentVariableW(L"PATH", path_value);
    WCHAR resolved_a[MAX_PATH] = {0};
    BOOL ok_a = config_resolve_rclone_path(NULL, resolved_a, MAX_PATH, NULL, 0);

    /* Case B: PATH without rclone.exe while the current directory holds one */
    SetEnvironmentVariableW(L"PATH", L"C:\\no_such_dir_xyz");
    WCHAR resolved_b[MAX_PATH] = {0};
    BOOL ok_b = config_resolve_rclone_path(NULL, resolved_b, MAX_PATH, NULL, 0);

    /* Case C: [Settings] RclonePath is a bare name without extension, found through PATH */
    SetEnvironmentVariableW(L"PATH", path_dir);
    write_text_file(ini_path, "[Settings]\r\nRclonePath=custom_tool\r\n");
    WCHAR resolved_c[MAX_PATH] = {0};
    BOOL ok_c = config_resolve_rclone_path(ini_path, resolved_c, MAX_PATH, NULL, 0);

    /* Case D: relative PATH entries would resolve against the current directory */
    WCHAR cwd_sub[MAX_PATH] = {0}, cwd_sub_rclone[MAX_PATH] = {0};
    swprintf_s(cwd_sub, MAX_PATH, L"%ls\\bin", cwd_dir);
    swprintf_s(cwd_sub_rclone, MAX_PATH, L"%ls\\rclone.exe", cwd_sub);
    CreateDirectoryW(cwd_sub, NULL);
    write_text_file(cwd_sub_rclone, "MZ_PLANTED");
    SetEnvironmentVariableW(L"PATH", L".;bin;%SystemRoot%\\no_such_dir");
    WCHAR resolved_d[MAX_PATH] = {0};
    BOOL ok_d = config_resolve_rclone_path(NULL, resolved_d, MAX_PATH, NULL, 0);

    /* Case E: drive-relative and root-relative RclonePath values point into the current directory */
    static char ini_e[MAX_PATH * 3];
    sprintf_s(ini_e, sizeof(ini_e), "[Settings]\r\nRclonePath=%c:rclone.exe\r\n", (char)cwd_dir[0]);
    write_text_file(ini_path, ini_e);
    WCHAR resolved_e1[MAX_PATH] = {0};
    static WCHAR error_e1[CONFIG_ERROR_CHARS];
    BOOL ok_e1 = config_resolve_rclone_path(ini_path, resolved_e1, MAX_PATH, error_e1, CONFIG_ERROR_CHARS);
    static char root_rel[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, cwd_rclone + 2, -1, root_rel, (int)sizeof(root_rel), NULL, NULL);
    sprintf_s(ini_e, sizeof(ini_e), "[Settings]\r\nRclonePath=%s\r\n", root_rel);
    write_text_file(ini_path, ini_e);
    WCHAR resolved_e2[MAX_PATH] = {0};
    static WCHAR error_e2[CONFIG_ERROR_CHARS];
    BOOL ok_e2 = config_resolve_rclone_path(ini_path, resolved_e2, MAX_PATH, error_e2, CONFIG_ERROR_CHARS);

    /* Case F: values too long for the path buffers fail cleanly instead of terminating the host */
    static char ini_f[4096];
    char long_name[1001];
    memset(long_name, 'a', 1000);
    long_name[1000] = '\0';
    sprintf_s(ini_f, sizeof(ini_f), "[Settings]\r\nRclonePath=tools\\%s.exe\r\n", long_name); /* Relative */
    write_text_file(ini_path, ini_f);
    WCHAR resolved_f1[MAX_PATH] = {0};
    static WCHAR error_f1[CONFIG_ERROR_CHARS];
    BOOL ok_f1 = config_resolve_rclone_path(ini_path, resolved_f1, MAX_PATH, error_f1, CONFIG_ERROR_CHARS);
    long_name[300] = '\0';
    sprintf_s(ini_f, sizeof(ini_f), "[Settings]\r\nRclonePath=%s\r\n", long_name); /* Bare, no extension */
    write_text_file(ini_path, ini_f);
    WCHAR resolved_f2[MAX_PATH] = {0};
    static WCHAR error_f2[CONFIG_ERROR_CHARS];
    BOOL ok_f2 = config_resolve_rclone_path(ini_path, resolved_f2, MAX_PATH, error_f2, CONFIG_ERROR_CHARS);
    static WCHAR long_path_env[2048];
    swprintf_s(long_path_env, _countof(long_path_env), L"C:\\%01100d;%ls", 0, path_dir);
    SetEnvironmentVariableW(L"PATH", long_path_env);
    DeleteFileW(ini_path);
    WCHAR resolved_f3[MAX_PATH] = {0};
    BOOL ok_f3 = config_resolve_rclone_path(NULL, resolved_f3, MAX_PATH, NULL, 0);

    SetCurrentDirectoryW(old_cwd);
    SetEnvironmentVariableW(L"PATH", old_path);
    free(old_path);

    EXPECT_TRUE(ok_a, "rclone.exe found through PATH");
    EXPECT_WSTR_EQ(resolved_a, expected, "PATH lookup skips empty/invalid entries and strips quotes");
    EXPECT_TRUE(!ok_b, "rclone.exe in the current directory must NOT be used");
    EXPECT_WSTR_EQ(resolved_b, L"rclone.exe", "Bare name returned when nothing is found");
    EXPECT_TRUE(ok_c, "Custom bare name found through PATH");
    EXPECT_WSTR_EQ(resolved_c, expected_custom, ".exe extension appended to extension-less RclonePath");
    EXPECT_TRUE(!ok_d && wcscmp(resolved_d, L"rclone.exe") == 0,
                "Relative PATH entries ('.', 'bin', unexpanded variables) are skipped");
    EXPECT_TRUE(!ok_e1 && !ok_e2 && wcsstr(error_e1, L"current drive or folder") != NULL &&
                wcsstr(error_e2, L"current drive or folder") != NULL,
                "Drive-relative and root-relative RclonePath values are refused with an error");
    EXPECT_TRUE(!ok_f1 && !ok_f2 && error_f1[0] != L'\0' && error_f2[0] != L'\0',
                "Over-long RclonePath values fail with an error, without a crash");
    EXPECT_TRUE(ok_f3 && wcscmp(resolved_f3, expected) == 0, "An over-long PATH entry is skipped");

    DeleteFileW(expected);
    DeleteFileW(expected_custom);
    DeleteFileW(cwd_rclone);
    DeleteFileW(cwd_sub_rclone);
    RemoveDirectoryW(cwd_sub);
    DeleteFileW(ini_path);
    RemoveDirectoryW(plugin_dir);
    RemoveDirectoryW(path_dir);
    RemoveDirectoryW(cwd_dir);
}

/* Mock callback state for test_wfx_routing_and_callbacks */
static int   g_mock_pwd_calls   = 0;
static int   g_mock_msgok_calls = 0;
static int   g_mock_log_calls   = 0;
static BOOL  g_mock_pwd_accept  = FALSE;
static WCHAR g_mock_last_log[256] = {0};

static void __stdcall mock_log_proc(int PluginNr, int MsgType, WCHAR* LogString) {
    (void)PluginNr;
    if (MsgType == MSGTYPE_IMPORTANTERROR && LogString) {
        g_mock_log_calls++;
        wcsncpy_s(g_mock_last_log, _countof(g_mock_last_log), LogString, _TRUNCATE);
    }
}

static BOOL __stdcall mock_request_proc(
    int PluginNr,
    int RequestType,
    WCHAR* CustomTitle,
    WCHAR* CustomText,
    WCHAR* ReturnedText,
    int maxlen
) {
    (void)PluginNr;
    (void)CustomTitle;
    (void)CustomText;
    if (RequestType == RT_Password) {
        g_mock_pwd_calls++;
        if (!g_mock_pwd_accept) {
            return FALSE;
        }
        wcsncpy_s(ReturnedText, (size_t)maxlen, L"secret", _TRUNCATE);
        return TRUE;
    }
    if (RequestType == RT_MsgOK) {
        g_mock_msgok_calls++;
        return TRUE;
    }
    return FALSE;
}

/* Test 8: with no TCRcloneBrowser.ini anywhere the plugin offers rclone's own configuration and writes nothing */
static void test_missing_ini_is_harmless(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, appdata_dir[MAX_PATH] = {0}, user_dir[MAX_PATH] = {0};
    WCHAR local[MAX_PATH] = {0}, saved_appdata[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"APPDATA", saved_appdata, MAX_PATH);
    make_temp_dir(L"rclone_noini_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_noini_appdata", appdata_dir, MAX_PATH);
    use_temp_appdata(appdata_dir, user_dir, MAX_PATH);
    swprintf_s(local, MAX_PATH, L"%ls\\extracted.txt", plugin_dir);
    config_set_plugin_dir(plugin_dir);
    WCHAR* old_path = dup_env(L"PATH");
    SetEnvironmentVariableW(L"PATH", L"C:\\no_such_dir_rclone_noini");

    FsDefaultParamStruct dps;
    memset(&dps, 0, sizeof(dps));
    dps.size = (int)sizeof(dps);
    WideCharToMultiByte(CP_ACP, 0, user_dir, -1, dps.DefaultIniName, (int)sizeof(dps.DefaultIniName), NULL, NULL);
    strcat_s(dps.DefaultIniName, sizeof(dps.DefaultIniName), "\\wincmd.ini");

    g_mock_pwd_calls = g_mock_msgok_calls = g_mock_log_calls = 0;
    EXPECT_TRUE(FsInitW(9, NULL, mock_log_proc, mock_request_proc) == 0, "FsInitW succeeds without INI");
    FsSetDefaultParams(&dps);

    PluginConfig cfg;
    EXPECT_TRUE(!config_load(&cfg) && cfg.config_count == 1, "No INI: config_load reports it, one configuration");
    EXPECT_WSTR_EQ(cfg.configs[0].alias, CONFIG_DEFAULT_ALIAS, "The default configuration's folder");
    EXPECT_TRUE(cfg.configs[0].path[0] == L'\0' && cfg.configs[0].settings_error[0] == L'\0',
                "It is rclone's own default file: no --config");
    EXPECT_TRUE(cfg.rclone_path[0] != L'\0', "rclone.exe path is still resolved (bare name when not found)");
    config_free(&cfg);

    WIN32_FIND_DATAW fd;
    HANDLE h = FsFindFirstW(L"\\", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE && wcscmp(fd.cFileName, CONFIG_DEFAULT_ALIAS) == 0 &&
                (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && !FsFindNextW(h, &fd),
                "The root lists the default configuration's folder only");
    FsFindClose(h);
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\MyConfig", &fd) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND,
                "An unknown configuration -> ERROR_PATH_NOT_FOUND");
    RemoteInfoStruct ri = {5, 0, {0, 0}, 0};
    WCHAR remote[] = L"\\MyConfig\\remote\\x.txt";
    EXPECT_TRUE(FsGetFileW(remote, local, 0, &ri) == FS_FILE_NOTFOUND &&
                GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES,
                "FsGetFileW -> FS_FILE_NOTFOUND and no local file is created");
    EXPECT_TRUE(g_mock_pwd_calls == 0 && g_mock_msgok_calls == 0, "No password prompt or popup");

    /* RemoveDirectoryW only succeeds on empty directories: nothing was written anywhere */
    EXPECT_TRUE(RemoveDirectoryW(plugin_dir), "Plugin directory is still empty (no INI auto-created)");
    EXPECT_TRUE(RemoveDirectoryW(user_dir), "Per-user settings directory is still empty (no INI auto-created)");
    RemoveDirectoryW(appdata_dir);
    SetEnvironmentVariableW(L"APPDATA", saved_appdata);
    SetEnvironmentVariableW(L"PATH", old_path);
    free(old_path);

    /* The sample TCRcloneBrowser.sample.ini the build stages next to this test is valid and all-commented */
    WCHAR sample_ini[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, sample_ini, MAX_PATH);
    WCHAR* slash = (n > 0 && n < MAX_PATH) ? wcsrchr(sample_ini, L'\\') : NULL;
    EXPECT_TRUE(slash != NULL, "Directory of the test executable is known");
    *slash = L'\0';
    wcscat_s(sample_ini, MAX_PATH, L"\\TCRcloneBrowser.sample.ini");
    EXPECT_TRUE(config_load_from_file(sample_ini, &cfg) && cfg.config_count == 1 &&
                wcscmp(cfg.configs[0].alias, CONFIG_DEFAULT_ALIAS) == 0 && cfg.configs[0].path[0] == L'\0',
                "Staged TCRcloneBrowser.sample.ini exists and has all configurations commented out");
    EXPECT_WSTR_EQ(cfg.root_name, CONFIG_DEFAULT_ROOT_NAME, "Sample INI leaves RootName commented out");
    EXPECT_TRUE(cfg.log_path[0] == L'\0', "Sample INI leaves logging off");
    config_free(&cfg);

    FsInitW(0, NULL, NULL, NULL);
}

/* Test 7: WFX virtual path validation and the missing rclone.exe diagnostic */
static void test_wfx_routing_and_callbacks(void) {
    WCHAR plugin_dir[MAX_PATH] = {0};
    WCHAR ini_path[MAX_PATH]   = {0};
    WCHAR conf[MAX_PATH]       = {0};
    WCHAR dummy_exe[MAX_PATH]  = {0};
    make_temp_dir(L"rclone_wfx_route", plugin_dir, MAX_PATH);
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(conf, MAX_PATH, L"%ls\\rclone.conf", plugin_dir);
    swprintf_s(dummy_exe, MAX_PATH, L"%ls\\rclone.exe", plugin_dir);
    write_text_file(conf, "[x]\ntype = local\n");
    write_text_file(ini_path, "[Configs]\r\nMine=rclone.conf\r\nBroken=missing.conf\r\n");
    config_set_plugin_dir(plugin_dir);

    WCHAR* saved_path = dup_env(L"PATH");
    SetEnvironmentVariableW(L"PATH", L"C:\\no_such_dir_rclone_test");

    FsInitW(7, NULL, mock_log_proc, mock_request_proc);

    WIN32_FIND_DATAW fd;
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(NULL, &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_INVALID_PARAMETER, "NULL Path rejected");
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\", NULL) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_INVALID_PARAMETER, "NULL FindData rejected");

    /* An unknown alias fails with ERROR_PATH_NOT_FOUND before anything else */
    g_mock_pwd_calls = g_mock_msgok_calls = g_mock_log_calls = 0;
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\UnknownAlias", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_PATH_NOT_FOUND, "Unknown configuration alias rejected");
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\UnknownAlias\\remote\\sub", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_PATH_NOT_FOUND, "Unknown configuration alias rejected below too");
    EXPECT_TRUE(g_mock_pwd_calls == 0 && g_mock_msgok_calls == 0,
                "Invalid paths must not prompt for a password or show error dialogs");

    /* Missing rclone.exe is reported (LogProc + RT_MsgOK) without asking for a password */
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\Mine", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_ACCESS_DENIED, "Missing rclone.exe: the configuration cannot be used");
    EXPECT_TRUE(g_mock_pwd_calls == 0, "Missing rclone.exe does not prompt for password");
    EXPECT_TRUE(g_mock_msgok_calls == 1 && g_mock_log_calls == 1, "Missing rclone.exe notifies user and log");
    EXPECT_TRUE(wcsstr(g_mock_last_log, L"rclone.exe not found") != NULL, "Log mentions rclone.exe not found");

    /* A file that is no Windows program: the version cannot be read, so the listing fails to start it */
    write_text_file(dummy_exe, "MZ");
    g_mock_pwd_calls = g_mock_msgok_calls = g_mock_log_calls = 0;
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\Mine", &fd) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_NOT_FOUND,
                "A file that is not a Windows program is not started");
    EXPECT_TRUE(g_mock_pwd_calls == 0 && g_mock_msgok_calls == 1 && wcsstr(g_mock_last_log, L"not a Windows program"),
                "It is reported once, without a password prompt");

    /* A configuration whose file is missing reports that, before rclone is started */
    g_mock_pwd_calls = g_mock_msgok_calls = g_mock_log_calls = 0;
    SetLastError(0);
    WCHAR missing_conf[MAX_PATH];
    swprintf_s(missing_conf, MAX_PATH, L"%ls\\missing.conf", plugin_dir);
    EXPECT_TRUE(FsFindFirstW(L"\\Broken", &fd) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED,
                "A missing configuration file is refused");
    EXPECT_TRUE(g_mock_pwd_calls == 0 && g_mock_msgok_calls == 1 && wcsstr(g_mock_last_log, missing_conf) != NULL,
                "The error names the missing file (rclone.exe is not even started)");

    /* A configured RclonePath that is missing fails loudly although <plugin_dir>\rclone.exe exists */
    write_text_file(ini_path, "[Settings]\r\nRclonePath=C:\\no_such_dir_rclone_test\\rclone.exe\r\n"
                              "[Configs]\r\nMine=rclone.conf\r\n");
    g_mock_pwd_calls = g_mock_msgok_calls = g_mock_log_calls = 0;
    SetLastError(0);
    EXPECT_TRUE(FsFindFirstW(L"\\Mine", &fd) == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED,
                "Missing RclonePath binary: the configuration cannot be used");
    EXPECT_TRUE(g_mock_pwd_calls == 0 && g_mock_msgok_calls == 1 && g_mock_log_calls == 1,
                "Missing RclonePath binary is reported once, without a password prompt");
    EXPECT_TRUE(wcsstr(g_mock_last_log, L"RclonePath=C:\\no_such_dir_rclone_test\\rclone.exe") != NULL &&
                wcsstr(g_mock_last_log, ini_path) != NULL,
                "The error names the configured path and the INI file that sets it");
    WCHAR remote_file[] = L"\\Mine\\x\\file.txt";
    WCHAR local_file[MAX_PATH];
    swprintf_s(local_file, MAX_PATH, L"%ls\\file.txt", plugin_dir);
    g_mock_pwd_calls = g_mock_msgok_calls = 0;
    EXPECT_TRUE(FsGetFileW(remote_file, local_file, 0, NULL) == FS_FILE_READERROR &&
                g_mock_pwd_calls == 0 && g_mock_msgok_calls == 1 &&
                GetFileAttributesW(local_file) == INVALID_FILE_ATTRIBUTES,
                "FsGetFileW refuses the same way and writes nothing");
    WCHAR remote_root[] = L"\\Mine\\x";
    EXPECT_TRUE(FsGetFileW(remote_root, local_file, 0, NULL) == FS_FILE_NOTFOUND, "A remote itself is no file");

    FsInitW(0, NULL, NULL, NULL);
    SetEnvironmentVariableW(L"PATH", saved_path);
    free(saved_path);
    DeleteFileW(dummy_exe);
    DeleteFileW(conf);
    DeleteFileW(ini_path);
    RemoveDirectoryW(plugin_dir);
}

/* Reads a whole file as a NUL-terminated byte string (caller frees); NULL when missing */
static char* read_all(const WCHAR* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD size = GetFileSize(h, NULL), got = 0;
    char* buf = (char*)malloc((size_t)size + 1);
    if (buf && ReadFile(h, buf, size, &got, NULL)) {
        buf[got] = '\0';
    } else {
        free(buf);
        buf = NULL;
    }
    CloseHandle(h);
    return buf;
}

/* [Settings] PasswordTimeoutSeconds: default, 0, first occurrence, invalid values keep the default */
static void test_password_timeout_setting(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, ini_path[MAX_PATH] = {0};
    make_temp_dir(L"rclone_timeout_plug", plugin_dir, MAX_PATH);
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    config_set_plugin_dir(plugin_dir);

    PluginConfig cfg;
    DeleteFileW(ini_path);
    config_load(&cfg);
    EXPECT_TRUE(cfg.password_timeout_s == 1800 && !cfg.password_timeout_reset_on_use,
                "Default without an INI: 30 minutes, not reset on use");
    config_free(&cfg);

    static const struct { const char* ini; BOOL expected; const char* what; } resets[] = {
        {"[Settings]\r\nPasswordTimeoutResetOnUse=yes\r\n", TRUE, "yes"},
        {"[Settings]\r\npasswordtimeoutresetonuse = TRUE \r\n", TRUE, "TRUE, trimmed, any case"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=On\r\n", TRUE, "On"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=1\r\n", TRUE, "1"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=no\r\n", FALSE, "no"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=0\r\n", FALSE, "0"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=maybe\r\n", FALSE, "Unrecognised value: no"},
        {"[Settings]\r\nPasswordTimeoutResetOnUse=no\r\nPasswordTimeoutResetOnUse=yes\r\n", FALSE, "First occurrence wins"},
        {"[Logging]\r\nPasswordTimeoutResetOnUse=yes\r\n", FALSE, "Outside [Settings] ignored"},
    };
    for (size_t i = 0; i < _countof(resets); ++i) {
        write_text_file(ini_path, resets[i].ini);
        config_load(&cfg);
        BOOL got = cfg.password_timeout_reset_on_use;
        config_free(&cfg);
        EXPECT_TRUE(got == resets[i].expected, resets[i].what);
    }
    static const struct { const char* ini; BOOL expected; const char* what; } conn[] = {
        {"[Settings]\r\nRclonePath=rclone.exe\r\n", TRUE, "ConnectionLog on by default"},
        {"[Settings]\r\nConnectionLog=no\r\n", FALSE, "ConnectionLog=no"},
        {"[Settings]\r\nConnectionLog=FALSE\r\n", FALSE, "ConnectionLog=FALSE, any case"},
        {"[Settings]\r\nConnectionLog=off\r\n", FALSE, "ConnectionLog=off"},
        {"[Settings]\r\nConnectionLog=0\r\n", FALSE, "ConnectionLog=0"},
        {"[Settings]\r\nConnectionLog=yes\r\n", TRUE, "ConnectionLog=yes"},
        {"[Settings]\r\nconnectionlog = Off \r\nConnectionLog=yes\r\n", FALSE, "ConnectionLog first occurrence, trimmed"},
        {"[Settings]\r\nConnectionLog=sometimes\r\n", TRUE, "ConnectionLog unrecognised: on"},
        {"[Logging]\r\nConnectionLog=no\r\n", TRUE, "ConnectionLog outside [Settings] ignored"},
    };
    for (size_t i = 0; i < _countof(conn); ++i) {
        write_text_file(ini_path, conn[i].ini);
        config_load(&cfg);
        BOOL got = cfg.connection_log;
        config_free(&cfg);
        EXPECT_TRUE(got == conn[i].expected, conn[i].what);
    }
    static const struct { const char* ini; DWORD expected; const char* what; } cases[] = {
        {"[Settings]\r\nRclonePath=rclone.exe\r\n", 1800, "Missing setting: default"},
        {"[Settings]\r\nPasswordTimeoutSeconds=0\r\n", 0, "0 = keep until Total Commander exits"},
        {"[settings]\r\n passwordtimeoutseconds = 60 \r\nPasswordTimeoutSeconds=5\r\n", 60, "First occurrence, trimmed"},
        {"[Settings]\r\nPasswordTimeoutSeconds=4294967295\r\n", 4294967295u, "Largest value"},
        {"[Settings]\r\nPasswordTimeoutSeconds=4294967296\r\n", 1800, "Overflow: default"},
        {"[Settings]\r\nPasswordTimeoutSeconds=-5\r\n", 1800, "Negative: default"},
        {"[Settings]\r\nPasswordTimeoutSeconds=30 min\r\n", 1800, "Not a plain number: default"},
        {"[Settings]\r\nPasswordTimeoutSeconds=\r\n", 1800, "Empty: default"},
        {"[Settings]\r\nPasswordTimeoutSeconds=abc\r\nPasswordTimeoutSeconds=60\r\n", 1800,
         "An invalid first occurrence is not replaced by a later one"},
        {"[Configs]\r\nPasswordTimeoutSeconds=D:\\rclone.conf\r\n", 1800, "Outside [Settings] it is a configuration alias"},
    };
    for (size_t i = 0; i < _countof(cases); ++i) {
        write_text_file(ini_path, cases[i].ini);
        config_load(&cfg);
        DWORD got = cfg.password_timeout_s;
        config_free(&cfg);
        EXPECT_TRUE(got == cases[i].expected, cases[i].what);
    }

    /* [Settings] ListingCacheSeconds follows the same rules */
    static const struct { const char* ini; DWORD expected; const char* what; } cache[] = {
        {"[Settings]\r\nRclonePath=rclone.exe\r\n", CONFIG_DEFAULT_LISTING_CACHE_S, "ListingCacheSeconds default 300"},
        {"[Settings]\r\nListingCacheSeconds=0\r\n", 0, "ListingCacheSeconds=0 turns it off"},
        {"[settings]\r\n listingcacheseconds = 600 \r\nListingCacheSeconds=1\r\n", 600,
         "ListingCacheSeconds first occurrence"},
        {"[Settings]\r\nListingCacheSeconds=1 min\r\n", CONFIG_DEFAULT_LISTING_CACHE_S, "ListingCacheSeconds not a number"},
        {"[Logging]\r\nListingCacheSeconds=7\r\n", CONFIG_DEFAULT_LISTING_CACHE_S, "ListingCacheSeconds outside [Settings]"},
    };
    for (size_t i = 0; i < _countof(cache); ++i) {
        write_text_file(ini_path, cache[i].ini);
        config_load(&cfg);
        DWORD got = cfg.listing_cache_s;
        config_free(&cfg);
        EXPECT_TRUE(got == cache[i].expected, cache[i].what);
    }

    DeleteFileW(ini_path);
    RemoveDirectoryW(plugin_dir);
}

/* Optional diagnostic log: [Logging] LogPath parsing, expansion, file creation, redaction */
static void test_logging(void) {
    WCHAR plugin_dir[MAX_PATH] = {0}, ini_path[MAX_PATH] = {0};
    WCHAR log_root[MAX_PATH] = {0}, log_file[MAX_PATH] = {0}, got[MAX_PATH];
    make_temp_dir(L"rclone_log_plug", plugin_dir, MAX_PATH);
    make_temp_dir(L"rclone_log_out", log_root, MAX_PATH);
    swprintf_s(ini_path, MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(log_file, MAX_PATH, L"%ls\\new dir\\sub\\TCRcloneBrowser.log", log_root);
    config_set_plugin_dir(plugin_dir);
    SetEnvironmentVariableW(L"TCRB_TEST_LOG_ROOT", log_root);

    /* Off by default: no [Logging] section */
    PluginConfig cfg;
    write_text_file(ini_path, "[Settings]\r\nRclonePath=rclone.exe\r\n");
    EXPECT_TRUE(config_load(&cfg), "INI without [Logging] loads");
    EXPECT_TRUE(cfg.log_path[0] == L'\0' && !log_enabled(), "Logging is off without LogPath");
    config_free(&cfg);

    /* First LogPath in [Logging] wins, environment variables are expanded; LogPath elsewhere is ignored */
    write_text_file(ini_path,
                    "[Settings]\r\nLogPath=C:\\settings.log\r\n"
                    "[logging]\r\n logpath = %TCRB_TEST_LOG_ROOT%\\new dir\\sub\\TCRcloneBrowser.log \r\n"
                    "LogPath=C:\\second.log\r\n");
    EXPECT_TRUE(config_load(&cfg), "INI with [Logging] loads");
    EXPECT_WSTR_EQ(cfg.log_path, L"%TCRB_TEST_LOG_ROOT%\\new dir\\sub\\TCRcloneBrowser.log",
                   "LogPath kept as written");
    config_free(&cfg);
    EXPECT_TRUE(log_enabled(), "config_load turns logging on");
    log_get_path(got, _countof(got));
    EXPECT_WSTR_EQ(got, log_file, "LogPath expanded");

    log_write(L"first line %d", 1);
    log_write(L"non-ASCII \u017dlu\u0165ou\u010dk\u00fd k\u016f\u0148 \u65e5\u672c");
    char* text = read_all(log_file);
    EXPECT_TRUE(text != NULL, "Log file and its missing parent directories created");
    BOOL has_first = strstr(text, "first line 1\r\n") != NULL;
    BOOL has_utf8  = strstr(text, "non-ASCII \xC5\xBDlu\xC5\xA5ou\xC4\x8Dk\xC3\xBD k\xC5\xAF\xC5\x88 \xE6\x97\xA5\xE6\x9C\xAC\r\n") != NULL;
    BOOL has_pid   = strstr(text, "[pid ") != NULL;
    BOOL no_bom    = (unsigned char)text[0] != 0xEF;
    free(text);
    EXPECT_TRUE(has_first && has_pid, "Lines are appended with a time/pid/tid prefix and CRLF");
    EXPECT_TRUE(has_utf8 && no_bom, "Lines are UTF-8 without a byte-order mark");

    /* The file is not kept open: it can be deleted, and the next line recreates it */
    EXPECT_TRUE(DeleteFileW(log_file), "Log file can be deleted while logging is on");
    log_write(L"after delete");
    text = read_all(log_file);
    EXPECT_TRUE(text != NULL && strstr(text, "after delete") != NULL, "Next line recreates the log file");
    free(text);

    /* A relative path (it would depend on Total Commander's current directory) or an empty value: off */
    write_text_file(ini_path, "[Logging]\r\nLogPath=relative\\TCRcloneBrowser.log\r\n");
    config_load(&cfg);
    config_free(&cfg);
    EXPECT_TRUE(!log_enabled(), "Relative LogPath leaves logging off");
    write_text_file(ini_path, "[Logging]\r\nLogPath=\r\n");
    config_load(&cfg);
    config_free(&cfg);
    EXPECT_TRUE(!log_enabled(), "Empty LogPath turns logging off");
    log_write(L"must not appear");
    text = read_all(log_file);
    EXPECT_TRUE(text != NULL && strstr(text, "must not appear") == NULL, "Nothing is written while logging is off");
    free(text);

    /* Removing the INI turns logging off as well */
    DeleteFileW(ini_path);
    log_configure(L"%TCRB_TEST_LOG_ROOT%\\x.log");
    EXPECT_TRUE(log_enabled(), "log_configure turns logging on directly");
    config_load(&cfg);
    config_free(&cfg);
    EXPECT_TRUE(!log_enabled(), "No INI: logging off");
    log_configure(L"%TCRB_TEST_LOG_ROOT%\\%TCRB_TEST_UNSET_VARIABLE%\\x.log");
    EXPECT_TRUE(!log_enabled(), "An unset variable in LogPath is an error: logging off, no literal folder");
    log_configure(log_file);
    EXPECT_TRUE(log_enabled(), "...and on again with every variable set");
    log_write(L"one\r\n2026-01-01 forged\u2028line");
    text = read_all(log_file);
    EXPECT_TRUE(text != NULL && strstr(text, "one  2026-01-01 forged line\r\n") != NULL,
                "Line breaks inside an entry are spaces: a name never forges a log line");
    free(text);
    log_configure(NULL);

    WCHAR dir1[MAX_PATH], dir2[MAX_PATH];
    swprintf_s(dir2, MAX_PATH, L"%ls\\new dir\\sub", log_root);
    swprintf_s(dir1, MAX_PATH, L"%ls\\new dir", log_root);
    DeleteFileW(log_file);
    RemoveDirectoryW(dir2);
    RemoveDirectoryW(dir1);
    RemoveDirectoryW(log_root);
    RemoveDirectoryW(plugin_dir);
    SetEnvironmentVariableW(L"TCRB_TEST_LOG_ROOT", NULL);
}

/* Target file names: only names Windows stores exactly as given are accepted */
/* Test 4: [Configs] parsing (paths resolved and checked, first alias wins) and the WFX root */
static void test_configs_parsing_and_wfx_root(void) {
    /* static: the frame stays below /analyze's 16 KB (C6262); every test runs once */
    static WCHAR plugin_dir[CONFIG_MAX_PATH] = {0}, ini_path[CONFIG_MAX_PATH] = {0};
    static WCHAR sub_dir[CONFIG_MAX_PATH] = {0}, a_conf[CONFIG_MAX_PATH] = {0}, b_conf[CONFIG_MAX_PATH] = {0};
    make_temp_dir(L"rclone_cfgs_plug", plugin_dir, CONFIG_MAX_PATH);
    swprintf_s(ini_path, CONFIG_MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    swprintf_s(sub_dir, CONFIG_MAX_PATH, L"%ls\\conf dir", plugin_dir);
    swprintf_s(a_conf, CONFIG_MAX_PATH, L"%ls\\a.conf", plugin_dir);
    swprintf_s(b_conf, CONFIG_MAX_PATH, L"%ls\\b.conf", sub_dir);
    CreateDirectoryW(sub_dir, NULL);
    write_text_file(a_conf, "[x]\ntype = local\n");
    write_text_file(b_conf, "[y]\ntype = local\n");
    config_set_plugin_dir(plugin_dir);
    SetEnvironmentVariableW(L"TCRB_TEST_CONF_DIR", sub_dir);

    static char ini[4096];
    static char a_utf8[CONFIG_MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, a_conf, -1, a_utf8, (int)sizeof(a_utf8), NULL, NULL);
    snprintf(ini, sizeof(ini),
             "[Configs]\r\n"
             "; Comment line with semicolon\r\n"
             "# Comment line with hash\r\n"
             ";DefaultConfig=%%APPDATA%%\\rclone\\rclone.conf\r\n"
             "Absolute=%s\r\n"
             "Relative = conf dir\\b.conf \r\n"
             "Expanded=\"%%TCRB_TEST_CONF_DIR%%\\b.conf\"\r\n"
             "Missing=nowhere.conf\r\n"
             "Unset=%%TCRB_NO_SUCH_VARIABLE%%\\b.conf\r\n"
             "DriveRelative=C:a.conf\r\n"
             "Invalid/Alias=a.conf\r\n"
             "..=a.conf\r\n"
             "Dot.=a.conf\r\n"
             "EmptyPath=\r\n"
             "absolute=conf dir\\b.conf\r\n",
             a_utf8);
    write_text_file(ini_path, ini);

    PluginConfig cfg;
    EXPECT_TRUE(config_load(&cfg), "config_load should succeed");
    EXPECT_TRUE(cfg.config_count == 6, "Six configurations: the unusable aliases and the empty path are skipped");
    static const WCHAR* const order[] = {L"Absolute", L"Relative", L"Expanded", L"Missing", L"Unset", L"DriveRelative"};
    for (size_t i = 0; i < _countof(order) && i < cfg.config_count; ++i) {
        EXPECT_WSTR_EQ(cfg.configs[i].alias, order[i], "File order kept");
    }
    const RcloneConfigEntry* e = config_find(&cfg, L"ABSOLUTE");
    EXPECT_TRUE(e != NULL && e->settings_error[0] == L'\0', "Absolute path, case-insensitive alias lookup");
    EXPECT_WSTR_EQ(e->path, a_conf, "A repeated alias keeps its first line");
    e = config_find(&cfg, L"Relative");
    EXPECT_TRUE(e != NULL && e->settings_error[0] == L'\0', "Relative path resolves");
    EXPECT_WSTR_EQ(e->path, b_conf, "Relative to the plugin folder, trimmed");
    e = config_find(&cfg, L"Expanded");
    EXPECT_TRUE(e != NULL && e->settings_error[0] == L'\0', "Environment variable expanded");
    EXPECT_WSTR_EQ(e->path, b_conf, "Quoted, expanded path");
    e = config_find(&cfg, L"Missing");
    EXPECT_TRUE(e != NULL && e->path[0] == L'\0' && wcsstr(e->settings_error, L"does not exist") != NULL &&
                    wcsstr(e->settings_error, ini_path) != NULL,
                "A missing file is listed, with an error naming the INI file");
    e = config_find(&cfg, L"Unset");
    EXPECT_TRUE(e != NULL && e->path[0] == L'\0' && wcsstr(e->settings_error, L"environment variable") != NULL,
                "An unset variable is an error, never a guess");
    e = config_find(&cfg, L"DriveRelative");
    EXPECT_TRUE(e != NULL && wcsstr(e->settings_error, L"current drive or folder") != NULL,
                "A drive-relative path is refused");
    EXPECT_TRUE(config_find(&cfg, L"NonExistent") == NULL && config_find(&cfg, CONFIG_DEFAULT_ALIAS) == NULL,
                "Unknown alias returns NULL; no default configuration beside [Configs]");
    config_free(&cfg);
    EXPECT_TRUE(cfg.configs == NULL && cfg.config_count == 0, "config_free resets the structure");

    /* The root lists the aliases in file order, as folders without a date */
    WIN32_FIND_DATAW fd;
    HANDLE h = FsFindFirstW(L"\\", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "FsFindFirstW on root '\\' should succeed");
    size_t seen = 0;
    do {
        if (seen == _countof(order)) { /* Then shortcuts to their files */
            EXPECT_TRUE((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && wcsstr(fd.cFileName, L".rclone-config.url") != NULL,
                        "After the aliases only shortcuts");
            continue;
        }
        EXPECT_TRUE(seen < _countof(order) && wcscmp(fd.cFileName, order[seen]) == 0, "Root item in file order");
        EXPECT_TRUE((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, "Root items are folders");
        EXPECT_TRUE(fd.ftLastWriteTime.dwHighDateTime == 0xFFFFFFFF && fd.ftLastWriteTime.dwLowDateTime == 0xFFFFFFFE,
                    "Aliases carry the 'no date' marker");
        seen++;
    } while (FsFindNextW(h, &fd));
    FsFindClose(h);
    EXPECT_TRUE(seen == _countof(order), "Every alias is enumerated exactly once");

    /* Without lines in [Configs] the default configuration is offered */
    write_text_file(ini_path, "[Settings]\r\nRclonePath=rclone.exe\r\n[Configs]\r\n;DefaultConfig=%APPDATA%\\rclone\\rclone.conf\r\n");
    EXPECT_TRUE(config_load(&cfg) && cfg.config_count == 1, "Empty [Configs]: one configuration");
    EXPECT_TRUE(wcscmp(cfg.configs[0].alias, CONFIG_DEFAULT_ALIAS) == 0 && cfg.configs[0].path[0] == L'\0',
                "The default configuration: rclone finds its file itself");
    config_free(&cfg);

    /* CsvSeparator: one of four, else the Windows list separator (0) */
    static const struct {
        const char* ini;
        char expected;
    } separators[] = {{"CsvSeparator=;", ';'}, {"CsvSeparator=,", ','}, {"CsvSeparator=|", '|'}, {"CsvSeparator=TAB", '\t'},
                      {"CsvSeparator=x", '\0'}, {"RootName=x", '\0'}, {"CsvSeparator=;\r\nCsvSeparator=,", ';'}};
    for (size_t i = 0; i < _countof(separators); ++i) {
        char text[128];
        snprintf(text, sizeof(text), "[Settings]\r\n%s\r\n", separators[i].ini);
        write_text_file(ini_path, text);
        EXPECT_TRUE(config_load(&cfg) && cfg.csv_separator == separators[i].expected, "CsvSeparator");
        config_free(&cfg);
    }

    /* Hundreds of configurations: the array grows */
    enum { CONFIG_COUNT = 300 };
    size_t cap = 64 + (size_t)CONFIG_COUNT * 32;
    char* content = (char*)malloc(cap);
    EXPECT_TRUE(content != NULL, "Allocate INI content");
    size_t len = (size_t)snprintf(content, cap, "[Configs]\r\n");
    for (int i = 0; i < CONFIG_COUNT && len < cap; ++i) {
        int wrote = snprintf(content + len, cap - len, "Config_%03d=a.conf\r\n", i);
        if (wrote < 0 || (size_t)wrote >= cap - len) break;
        len += (size_t)wrote;
    }
    BOOL written = write_text_file(ini_path, content);
    free(content);
    EXPECT_TRUE(written, "Write large INI");
    EXPECT_TRUE(config_load(&cfg) && cfg.config_count == CONFIG_COUNT, "All 300 configurations parsed");
    e = config_find(&cfg, L"Config_299");
    EXPECT_TRUE(e != NULL && wcscmp(e->path, a_conf) == 0, "Last configuration present");
    config_free(&cfg);

    SetEnvironmentVariableW(L"TCRB_TEST_CONF_DIR", NULL);
    DeleteFileW(ini_path);
    DeleteFileW(a_conf);
    DeleteFileW(b_conf);
    RemoveDirectoryW(sub_dir);
    RemoveDirectoryW(plugin_dir);
}

/* Loads `ini` (UTF-8) from plugin_dir and returns the configuration `alias` in *cfg (NULL when missing) */
static const RcloneConfigEntry* load_entry(const WCHAR* plugin_dir, const char* ini, const WCHAR* alias,
                                           PluginConfig* cfg) {
    WCHAR ini_path[CONFIG_MAX_PATH];
    swprintf_s(ini_path, CONFIG_MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    write_text_file(ini_path, ini);
    config_load(cfg);
    return config_find(cfg, alias);
}

/* config_wildcard_match: '*' and '?', case ignored, no exponential blow-up */
static void test_wildcard_match(void) {
    static const struct { const WCHAR* pattern; const WCHAR* name; BOOL match; } cases[] = {
        {L"*", L"", TRUE},          {L"*", L"anything", TRUE},  {L"", L"", TRUE},          {L"", L"a", FALSE},
        {L"a", L"A", TRUE},         {L"a?c", L"abc", TRUE},     {L"a?c", L"ac", FALSE},    {L"a*c", L"ac", TRUE},
        {L"a*c", L"abbbc", TRUE},   {L"a*c", L"abbcb", FALSE},  {L"*c", L"abc", TRUE},     {L"a*", L"b", FALSE},
        {L"a*b*c", L"axbyc", TRUE}, {L"a*b*c", L"axcyb", FALSE}, {L"**a", L"ba", TRUE},    {L"\u010d*", L"\u010ce", TRUE},
        {L"s3_*", L"s3_", TRUE},    {L"?", L"", FALSE},
    };
    for (size_t i = 0; i < _countof(cases); ++i) {
        char what[128];
        snprintf(what, sizeof(what), "'%ls' %s '%ls'", cases[i].pattern, cases[i].match ? "matches" : "does not match",
                 cases[i].name);
        EXPECT_TRUE(config_wildcard_match(cases[i].pattern, wcslen(cases[i].pattern), cases[i].name) == cases[i].match,
                    what);
    }
    EXPECT_TRUE(config_wildcard_match(L"abX", 2, L"ab"), "Only pattern_len characters of the pattern count");
    /* Patterns that make naive backtracking exponential finish at once */
    static WCHAR name[MAX_PATH], pattern[MAX_PATH];
    for (int i = 0; i < MAX_PATH - 1; ++i) name[i] = L'a';
    name[MAX_PATH - 1] = L'\0';
    for (int i = 0; i < 60; i += 2) {
        pattern[i]     = L'*';
        pattern[i + 1] = L'a';
    }
    pattern[60] = L'b';
    pattern[61] = L'\0';
    ULONGLONG started = GetTickCount64();
    EXPECT_TRUE(!config_wildcard_match(pattern, wcslen(pattern), name) && GetTickCount64() - started < 1000,
                "'*a*a...b' against 'aaa...' fails quickly");
}

/* [Config: <alias>] sections: PasswordCommand resolved and checked, environment variables expanded */
static void test_config_sections(void) {
    /* static: the frame stays below /analyze's 16 KB (C6262); every test runs once */
    static WCHAR plugin_dir[CONFIG_MAX_PATH] = {0}, tools_dir[CONFIG_MAX_PATH] = {0};
    static WCHAR conf[CONFIG_MAX_PATH] = {0}, tool[CONFIG_MAX_PATH] = {0};
    static WCHAR quoted_tool[CONFIG_MAX_PATH] = {0}, plugin_tool[CONFIG_MAX_PATH] = {0}, expected[CONFIG_MAX_PATH * 2];
    make_temp_dir(L"rclone_sect_plug", plugin_dir, CONFIG_MAX_PATH);
    swprintf_s(tools_dir, CONFIG_MAX_PATH, L"%ls\\my tools", plugin_dir);
    CreateDirectoryW(tools_dir, NULL);
    swprintf_s(conf, CONFIG_MAX_PATH, L"%ls\\rclone.conf", plugin_dir);
    swprintf_s(tool, CONFIG_MAX_PATH, L"%ls\\get-pw.exe", tools_dir);
    swprintf_s(quoted_tool, CONFIG_MAX_PATH, L"\"%ls\"", tool);
    swprintf_s(plugin_tool, CONFIG_MAX_PATH, L"%ls\\pwtool.exe", plugin_dir);
    write_text_file(conf, "[x]\ntype = local\n");
    write_text_file(tool, "MZ");
    write_text_file(plugin_tool, "MZ");
    config_set_plugin_dir(plugin_dir);
    WCHAR* old_path = dup_env(L"PATH");
    SetEnvironmentVariableW(L"PATH", L"C:\\no_such_dir_rclone_sect");
    static char tool_utf8[CONFIG_MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, tool, -1, tool_utf8, (int)sizeof(tool_utf8), NULL, NULL);

    PluginConfig cfg;
    static char ini[8192];
    const RcloneConfigEntry* e;

    /* The section before or after [Configs], the case of the alias ignored, the first occurrence wins */
    e = load_entry(plugin_dir,
                   "[config: mine]\r\nPasswordCommand=pwtool\r\nPasswordCommand=ignored\r\n"
                   "[Configs]\r\nMine=rclone.conf\r\nOther=rclone.conf\r\n"
                   "[Config: Nobody]\r\nPasswordCommand=missing\r\n", L"Mine", &cfg);
    swprintf_s(expected, _countof(expected), L"\"%ls\"", plugin_tool);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "PasswordCommand usable");
    EXPECT_WSTR_EQ(e->password_command, expected, "First occurrence");
    e = config_find(&cfg, L"Other");
    EXPECT_TRUE(e && e->password_command[0] == L'\0' && e->settings_error[0] == L'\0',
                "Settings of one section never reach another configuration; unknown aliases are ignored");
    config_free(&cfg);

    /* PasswordFile is no setting: rclone cannot read a password file itself, so neither does the plugin */
    e = load_entry(plugin_dir, "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordFile=missing.txt\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->password_command[0] == L'\0' && e->settings_error[0] == L'\0', "PasswordFile is ignored");
    config_free(&cfg);

    /* PasswordCommand: an existing path is that program, in double quotes */
    snprintf(ini, sizeof(ini), "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%s\r\n", tool_utf8);
    e = load_entry(plugin_dir, ini, L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "PasswordCommand: a path with spaces");
    EXPECT_WSTR_EQ(e->password_command, quoted_tool, "Passed in double quotes, so rclone does not split it");
    config_free(&cfg);
    e = load_entry(plugin_dir, "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=pwtool\r\n", L"Mine",
                   &cfg);
    swprintf_s(expected, _countof(expected), L"\"%ls\"", plugin_tool);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "PasswordCommand: a bare name in the plugin folder");
    EXPECT_WSTR_EQ(e->password_command, expected, "Bare name resolved, .exe added");
    config_free(&cfg);

    /* A command line as rclone splits it */
    snprintf(ini, sizeof(ini),
             "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=\"%s\" --name \"rclone \"\"main\"\"\"\r\n",
             tool_utf8);
    e = load_entry(plugin_dir, ini, L"Mine", &cfg);
    swprintf_s(expected, _countof(expected), L"\"%ls\" --name \"rclone \"\"main\"\"\"", tool);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "A quoted program with arguments");
    EXPECT_WSTR_EQ(e->password_command, expected, "The INI's own quotes are put back when the value holds more");
    config_free(&cfg);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=\"keepassxc-cli show db.kdbx rclone\"\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "A bare program name with arguments (looked up by rclone)");
    EXPECT_WSTR_EQ(e->password_command, L"keepassxc-cli show db.kdbx rclone", "Quotes around the whole value removed");
    config_free(&cfg);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=C:\\Tools\\pw.exe --x\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && wcsstr(e->settings_error, L"does not exist"), "A missing program is refused");
    config_free(&cfg);

    static const struct { const char* value; const WCHAR* in_error; const char* what; } bad[] = {
        {"pw-missing", L"neither in the plugin folder nor in PATH", "A bare name that is nowhere"},
        {"tools\\pw.exe --name x", L"current drive or folder", "A relative program"},
        {"\"unclosed --name", L"rclone can split", "An unclosed quote"},
        {"get\"pw --name", L"rclone can split", "A quote inside a plain field"},
        {"pwtool  --name", L"rclone can split", "Two spaces in a row (an empty argument)"},
        {"\"pw\"x --name", L"rclone can split", "Text after a closing quote"},
    };
    for (size_t i = 0; i < _countof(bad); ++i) {
        snprintf(ini, sizeof(ini), "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%s\r\n",
                 bad[i].value);
        e = load_entry(plugin_dir, ini, L"Mine", &cfg);
        EXPECT_TRUE(e && e->password_command[0] == L'\0' && wcsstr(e->settings_error, bad[i].in_error) != NULL,
                    bad[i].what);
        config_free(&cfg);
    }

    /* Environment variables: %RCLONE_PASSWORD_COMMAND% takes over the command set for rclone itself */
    static WCHAR env_command[CONFIG_MAX_PATH * 2];
    swprintf_s(env_command, _countof(env_command), L"\"%ls\" show --no-password \"C:\\Keys\\a b.kdbx\" rclone", tool);
    SetEnvironmentVariableW(L"TCRB_TEST_PW_COMMAND", env_command);
    SetEnvironmentVariableW(L"TCRB_TEST_TOOLS", tools_dir);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%TCRB_TEST_PW_COMMAND%\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "A command line from an environment variable");
    EXPECT_WSTR_EQ(e->password_command, env_command, "Taken over as it is");
    config_free(&cfg);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=\"%TCRB_TEST_PW_COMMAND%\"\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0' && wcscmp(e->password_command, env_command) == 0,
                "Quotes around the variable are the INI's");
    config_free(&cfg);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%TCRB_TEST_TOOLS%\\get-pw.exe\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0' && wcscmp(e->password_command, quoted_tool) == 0,
                "A path built from a variable, with a space after expansion, is quoted");
    config_free(&cfg);
    SetEnvironmentVariableW(L"TCRB_TEST_PW_COMMAND", L"\"C:\\no such\\pw.exe\" --x");
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%TCRB_TEST_PW_COMMAND%\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && wcsstr(e->settings_error, L"does not exist: C:\\no such\\pw.exe"),
                "The expanded command is checked like a written one");
    config_free(&cfg);
    SetEnvironmentVariableW(L"TCRB_TEST_PW_COMMAND", NULL);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=%TCRB_TEST_PW_COMMAND%\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->password_command[0] == L'\0' &&
                    wcsstr(e->settings_error, L"PasswordCommand=%TCRB_TEST_PW_COMMAND%") &&
                    wcsstr(e->settings_error, L"environment variable that is not set"),
                "An unset variable is an error, never passed on as text");
    config_free(&cfg);
    SetEnvironmentVariableW(L"TCRB_TEST_TOOLS", NULL);

    /* ServerModTime: yes is every remote, no none, else patterns; the first occurrence wins */
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\nOther=rclone.conf\r\n[Config: Mine]\r\nservermodtime = On\r\n"
                   "ServerModTime=no\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && wcscmp(e->server_modtime, L"*") == 0 && e->settings_error[0] == L'\0' &&
                    config_remote_matches(e->server_modtime, L"any") && !config_remote_matches(e->server_modtime, NULL) &&
                    !config_remote_matches(e->server_modtime, L""),
                "ServerModTime=On: every remote, never the configuration itself");
    e = config_find(&cfg, L"Other");
    EXPECT_TRUE(e && e->server_modtime[0] == L'\0' && !config_remote_matches(e->server_modtime, L"any"), "None for an alias without it");
    config_free(&cfg);
    e = load_entry(plugin_dir, "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nServerModTime=off\r\n", L"Mine",
                   &cfg);
    EXPECT_TRUE(e && e->server_modtime[0] == L'\0' && e->settings_error[0] == L'\0', "ServerModTime=off: none");
    config_free(&cfg);
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nServerModTime= s3_* ,, My Drive ,swift?\t\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0', "ServerModTime with patterns");
    EXPECT_WSTR_EQ(e->server_modtime, L"s3_*,My Drive,swift?", "Spaces around patterns and empty ones dropped");
    EXPECT_TRUE(config_remote_matches(e->server_modtime, L"s3_cesnet-cl4_arch-math") && config_remote_matches(e->server_modtime, L"S3_X") &&
                    config_remote_matches(e->server_modtime, L"s3_") && config_remote_matches(e->server_modtime, L"my drive") &&
                    config_remote_matches(e->server_modtime, L"swift1"),
                "Matching remotes, case ignored");
    EXPECT_TRUE(!config_remote_matches(e->server_modtime, L"xs3_a") && !config_remote_matches(e->server_modtime, L"s3") &&
                    !config_remote_matches(e->server_modtime, L"My Drive 2") && !config_remote_matches(e->server_modtime, L"swift") &&
                    !config_remote_matches(e->server_modtime, L"smb_nas"),
                "Others do not match");
    config_free(&cfg);
    static char long_ini[CONFIG_MAX_PATH * 2 + 128];
    static const char long_head[] = "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nServerModTime=";
    memcpy(long_ini, long_head, sizeof(long_head) - 1);
    memset(long_ini + sizeof(long_head) - 1, 'a', CONFIG_MAX_PATH + 10);
    memcpy(long_ini + sizeof(long_head) - 1 + CONFIG_MAX_PATH + 10, "\r\n", 3);
    e = load_entry(plugin_dir, long_ini, L"Mine", &cfg);
    EXPECT_TRUE(e && e->server_modtime[0] == L'\0' && wcsstr(e->settings_error, L"ServerModTime=") != NULL,
                "Too long a ServerModTime is an error, never a cut pattern");
    config_free(&cfg);

    /* NoModTime, timeouts and the Google Drive settings */
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\nOther=rclone.conf\r\n[Config: Mine]\r\nNoModTime=gd_*\r\n"
                   "ConnectTimeoutSeconds=10\r\nConnectTimeoutSeconds=99\r\nLowLevelRetries=0\r\nDriveSkipGdocs=yes\r\n"
                   "DriveSkipShortcuts=1\r\nDriveSharedWithMe=on\r\nDriveTrashedOnly=no\r\n"
                   "DriveExportFormats= docx, xlsx ,pdf\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->settings_error[0] == L'\0' && config_remote_matches(e->no_modtime, L"gd_work") &&
                    !config_remote_matches(e->no_modtime, L"s3_a") && e->connect_timeout_s == 10 &&
                    e->low_level_retries == 0 && e->drive_skip_gdocs && e->drive_skip_shortcuts &&
                    e->drive_shared_with_me && !e->drive_trashed_only,
                "NoModTime, ConnectTimeoutSeconds (first), LowLevelRetries=0, Drive switches");
    EXPECT_WSTR_EQ(e->drive_export_formats, L"docx,xlsx,pdf", "DriveExportFormats without spaces");
    e = config_find(&cfg, L"Other");
    EXPECT_TRUE(e && e->no_modtime[0] == L'\0' && e->connect_timeout_s == 0 && e->low_level_retries == -1 &&
                    !e->drive_skip_gdocs && e->drive_export_formats[0] == L'\0',
                "An alias without them keeps rclone's defaults");
    EXPECT_TRUE(e && e->version_at_auto && e->version_at[0] == L'\0', "VersionAt not given: by the remote's type");
    config_free(&cfg);

    /* VersionAt */
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\nOff=rclone.conf\r\nAll=rclone.conf\r\nEmpty=rclone.conf\r\n"
                   "[Config: Mine]\r\nVersionAt=s3_*, crypt_s3\r\nVersionAt=no\r\n[Config: Off]\r\nVersionAt=no\r\n"
                   "[Config: All]\r\nVersionAt=yes\r\n[Config: Empty]\r\nVersionAt=\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && !e->version_at_auto && config_remote_matches(e->version_at, L"crypt_s3") &&
                    config_remote_matches(e->version_at, L"S3_x") && !config_remote_matches(e->version_at, L"b2"),
                "VersionAt=<patterns>: those remotes, the first occurrence wins");
    e = config_find(&cfg, L"Off");
    EXPECT_TRUE(e && !e->version_at_auto && !config_remote_matches(e->version_at, L"s3_x"), "VersionAt=no: none");
    e = config_find(&cfg, L"All");
    EXPECT_TRUE(e && !e->version_at_auto && config_remote_matches(e->version_at, L"anything"), "VersionAt=yes: all");
    e = config_find(&cfg, L"Empty");
    EXPECT_TRUE(e && e->version_at_auto, "VersionAt= (empty): as not given");
    config_free(&cfg);
    static const struct { const char* line; const WCHAR* in_error; const char* what; } bad_options[] = {
        {"ConnectTimeoutSeconds=0", L"from 1 to 86400", "A connect timeout of 0"},
        {"ConnectTimeoutSeconds=10s", L"from 1 to 86400", "A connect timeout with a unit"},
        {"ConnectTimeoutSeconds=86401", L"from 1 to 86400", "Too long a connect timeout"},
        {"LowLevelRetries=-1", L"from 0 to 100", "Negative retries"},
        {"LowLevelRetries=101", L"from 0 to 100", "Too many retries"},
        {"DriveExportFormats=docx --config x", L"letters and digits", "Export formats with an option"},
        {"DriveExportFormats=d\"ocx", L"letters and digits", "Export formats with a quote"},
        {"DriveExportFormats=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", L"too long",
         "Too long export formats"},
    };
    for (size_t i = 0; i < _countof(bad_options); ++i) {
        snprintf(ini, sizeof(ini), "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\n%s\r\n", bad_options[i].line);
        e = load_entry(plugin_dir, ini, L"Mine", &cfg);
        EXPECT_TRUE(e && wcsstr(e->settings_error, bad_options[i].in_error) != NULL && e->connect_timeout_s == 0 &&
                        e->low_level_retries == -1 && e->drive_export_formats[0] == L'\0',
                    bad_options[i].what);
        config_free(&cfg);
    }

    /* An empty value is not set but still the first occurrence */
    e = load_entry(plugin_dir,
                   "[Configs]\r\nMine=rclone.conf\r\n[Config: Mine]\r\nPasswordCommand=\r\nPasswordCommand=pwtool\r\n",
                   L"Mine", &cfg);
    EXPECT_TRUE(e && e->password_command[0] == L'\0' && e->settings_error[0] == L'\0', "An empty first value wins");
    config_free(&cfg);

    /* The default configuration has a section too */
    e = load_entry(plugin_dir, "[Config: DefaultConfig]\r\nPasswordCommand=pwtool\r\n", CONFIG_DEFAULT_ALIAS, &cfg);
    swprintf_s(expected, _countof(expected), L"\"%ls\"", plugin_tool);
    EXPECT_TRUE(e && e->path[0] == L'\0' && wcscmp(e->password_command, expected) == 0,
                "[Config: DefaultConfig] applies to the default configuration");
    config_free(&cfg);

    SetEnvironmentVariableW(L"PATH", old_path);
    free(old_path);
    WCHAR ini_path[CONFIG_MAX_PATH];
    swprintf_s(ini_path, CONFIG_MAX_PATH, L"%ls\\%ls", plugin_dir, CONFIG_INI_FILENAME);
    DeleteFileW(ini_path);
    DeleteFileW(conf);
    DeleteFileW(tool);
    DeleteFileW(plugin_tool);
    RemoveDirectoryW(tools_dir);
    RemoveDirectoryW(plugin_dir);
}

static void test_plain_file_names(void) {
    static const WCHAR* const plain[] = {
        L"C:\\t\\readme.txt", L"C:/t/.bashrc", L"a.b.c", L"..x", L"CONSOLE.log", L"COM10", L"LPT", L"x CON",
        L"\\\\server\\share\\nul-device.txt", L"\u017Elu\u0165ou\u010Dk\u00FD k\u016F\u0148.txt",
    };
    static const WCHAR* const refused[] = {
        L"C:\\t\\a:b", L"C:\\t\\file.txt:Zone.Identifier", L"C:\\t\\CON", L"nul.txt", L"Aux.tar.gz",
        L"com1", L"LPT9.log", L"COM\u00B9", L"CON .txt", L"conin$", L"CONOUT$.x", L"C:\\t\\a.", L"a ",
        L"C:\\t\\", L"C:/t/", L"", L"a?b", L"a*b", L"a<b", L"a>b", L"a|b", L"a\"b", L"tab\there",
    };
    for (size_t i = 0; i < _countof(plain); ++i) {
        EXPECT_TRUE(config_is_plain_file_name(plain[i]), "An ordinary file name is accepted");
    }
    for (size_t i = 0; i < _countof(refused); ++i) {
        EXPECT_TRUE(!config_is_plain_file_name(refused[i]),
                    "A stream, device, trailing dot/space or forbidden character is refused");
    }
    EXPECT_TRUE(!config_is_plain_file_name(NULL), "NULL is refused");
    EXPECT_TRUE(!config_is_plain_file_name(L"C:\\t\\x\u202Etxt.exe") && !config_is_plain_file_name(L"a\u2066b"),
                "A bidi override or isolate is refused");

    static const WCHAR* const plain_paths[] = {
        L"C:\\t\\readme.txt", L"c:/t/sub dir/a.b", L"\\\\server\\share\\d\\x.txt", L"\\\\?\\C:\\t\\x",
        L"\\\\?\\UNC\\server\\share\\x", L"D:\\x", L"C:\\t\\..x\\y",
    };
    static const WCHAR* const refused_paths[] = {
        L"C:\\t\\foo.\\x.txt", L"C:\\t\\foo \\x.txt", L"C:\\t\\CON\\x.txt", L"C:\\t\\a:b\\x.txt",
        L"C:\\t\\..\\x.txt", L"C:\\t\\.\\x.txt", L"C:\\t\\x\\", L"C:\\", L"x.txt", L"\\x.txt", L"C:x.txt",
        L"\\\\server\\share", L"\\\\server\\x.txt", L"\\\\?\\C:\\t\\a.", L"C:\\t\\d\u202E\\x",
        L"C:\\t\\nul.d\\x", L"",
    };
    for (size_t i = 0; i < _countof(plain_paths); ++i) {
        EXPECT_TRUE(config_is_plain_local_path(plain_paths[i]), "An ordinary local path is accepted");
    }
    for (size_t i = 0; i < _countof(refused_paths); ++i) {
        EXPECT_TRUE(!config_is_plain_local_path(refused_paths[i]),
                    "A folder or file Windows would store under another name, or no absolute file path, is refused");
    }
    EXPECT_TRUE(!config_is_plain_local_path(NULL), "NULL path is refused");
}

int main(void) {
    /* No modal system dialog (crash, missing disk, failed start) may stop an unattended CI run */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE); /* Invalid parameters, e.g. an overflowing wcscat_s */
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    printf("Running TCRcloneBrowser configuration unit tests...\n");

    /* Never pick up the developer's own %APPDATA%\GHISLER\TCRcloneBrowser.ini */
    WCHAR appdata_dir[MAX_PATH] = {0}, user_dir[MAX_PATH] = {0};
    make_temp_dir(L"rclone_test_noappdata", appdata_dir, MAX_PATH);
    use_temp_appdata(appdata_dir, user_dir, MAX_PATH);

    test_plugin_dir_and_default_params();
    test_ini_path_resolution_priority();
    test_rclone_binary_resolution();
    test_configs_parsing_and_wfx_root();
    test_ini_encodings_and_syntax();
    test_root_name();
    test_rclone_lookup_ignores_current_directory();
    test_wfx_routing_and_callbacks();
    test_missing_ini_is_harmless();
    test_logging();
    test_password_timeout_setting();
    test_plain_file_names();
    test_wildcard_match();
    test_config_sections();

    RemoveDirectoryW(user_dir);
    RemoveDirectoryW(appdata_dir);

#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
    EXPECT_TRUE(_CrtCheckMemory(), "CRT heap integrity check must pass");
#endif

    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    } else {
        printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
        return 1;
    }
}
