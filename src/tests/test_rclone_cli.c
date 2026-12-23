#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#define _CRTDBG_MAP_ALLOC
#include <stdlib.h>
#include <crtdbg.h>
#else
#include <stdlib.h>
#endif
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "fsplugin.h"
#include "rclone_cli.h"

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
    if (wcscmp((actual), (expected)) != 0) { \
        printf("[FAIL] %s:%d: %s (expected '%ls', got '%ls')\n", \
               __FUNCTION__, __LINE__, (msg), (expected), (actual)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

/* The fake rclone.exe built next to this test (fake_rclone.c) */
static WCHAR g_fake[MAX_PATH];
static WCHAR g_test_dir[MAX_PATH]; /* The folder of both, without a trailing separator */

static BOOL locate_fake(void) {
    DWORD len = GetModuleFileNameW(NULL, g_fake, MAX_PATH);
    WCHAR* slash = (len > 0 && len < MAX_PATH) ? wcsrchr(g_fake, L'\\') : NULL;
    if (!slash) return FALSE;
    wcsncpy_s(g_test_dir, MAX_PATH, g_fake, (size_t)(slash - g_fake));
    wcscpy_s(slash + 1, MAX_PATH - (size_t)(slash + 1 - g_fake), L"fake_rclone.exe");
    return GetFileAttributesW(g_fake) != INVALID_FILE_ATTRIBUTES;
}

/* One static RcloneAccess: a compound literal per call would cost stack space each (/analyze C6262) */
static const RcloneAccess* ACCESS(const WCHAR* config, const WCHAR* password, const WCHAR* command) {
    static RcloneAccess access;
    access.config_path      = config;
    access.password         = password;
    access.password_command = command;
    access.options          = NULL;
    return &access;
}

static RcloneResult run_fake(const WCHAR* args, const RcloneAccess* access, const RcloneExecOptions* opts,
                             RcloneCommandOutput* out) {
    return rclone_exec_command(g_fake, access, args, opts, out);
}

static unsigned long long ft_u64(FILETIME ft) {
    return ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

/* FILETIME ticks of a UTC time, plus `ms` milliseconds */
static unsigned long long utc_ticks(WORD y, WORD mo, WORD d, WORD h, WORD mi, WORD s, unsigned ms) {
    SYSTEMTIME st = {y, mo, 0, d, h, mi, s, 0};
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    return ft_u64(ft) + (unsigned long long)ms * 10000ull;
}

static const WIN32_FIND_DATAW* find_entry(const WIN32_FIND_DATAW* items, size_t count, const WCHAR* name) {
    for (size_t i = 0; i < count; ++i) {
        if (wcscmp(items[i].cFileName, name) == 0) return &items[i];
    }
    return NULL;
}

static BOOL is_unknown_time(FILETIME ft) {
    return ft.dwHighDateTime == 0xFFFFFFFF && ft.dwLowDateTime == 0xFFFFFFFE;
}

static BOOL file_equals(const WCHAR* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    char buf[256];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf), &got, NULL) && got == strlen(text) && memcmp(buf, text, got) == 0;
    CloseHandle(h);
    return ok;
}

/* TRUE when the file's first 8 KiB hold `text` */
static BOOL file_contains(const WCHAR* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    static char buf[8192];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, NULL);
    CloseHandle(h);
    if (!ok) return FALSE;
    buf[got] = '\0';
    return strstr(buf, text) != NULL;
}

static BOOL write_text_file(const WCHAR* path, const char* content) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    DWORD written = 0;
    BOOL ok = WriteFile(h, content, (DWORD)strlen(content), &written, NULL) && written == strlen(content);
    CloseHandle(h);
    return ok;
}

/* Number of "~rc*.tmp" files left in `dir` */
static int count_partial_files(const WCHAR* dir) {
    WCHAR pattern[MAX_PATH];
    swprintf_s(pattern, MAX_PATH, L"%ls\\~rc*.tmp", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++;
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

/* Argument quoting and the rclone path of a Total Commander path */
static void test_quote_and_paths(void) {
    WCHAR* q = rclone_quote_arg(L"plain");
    EXPECT_TRUE(q != NULL, "Quote plain");
    EXPECT_WSTR_EQ(q, L"\"plain\"", "Plain argument");
    free(q);
    q = rclone_quote_arg(L"");
    EXPECT_WSTR_EQ(q, L"\"\"", "Empty argument");
    free(q);
    q = rclone_quote_arg(L"C:\\dir\\");
    EXPECT_WSTR_EQ(q, L"\"C:\\dir\\\\\"", "Trailing backslash doubled");
    free(q);
    const WCHAR* nasty[] = {L"simple", L"with space", L"quote\"inside", L"\"", L"\\\"", L"back\\\\\"slash",
                            L"trail\\", L"trail\\\\", L"r:odd [dir] & (x) ^ 100%", L"\u00fcn\u65e5"};
    for (size_t i = 0; i < _countof(nasty); ++i) {
        q = rclone_quote_arg(nasty[i]);
        EXPECT_TRUE(q != NULL, "Quote nasty argument");
        size_t cmd_len = wcslen(q) + 16;
        WCHAR* cmd = (WCHAR*)malloc(cmd_len * sizeof(WCHAR));
        EXPECT_TRUE(cmd != NULL, "Allocate");
        swprintf_s(cmd, cmd_len, L"prog.exe %ls", q);
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(cmd, &argc);
        BOOL same = argv != NULL && argc == 2 && wcscmp(argv[1], nasty[i]) == 0;
        LocalFree(argv);
        free(cmd);
        free(q);
        EXPECT_TRUE(same, "Argument survives the CommandLineToArgvW round-trip as one token");
    }

    WCHAR path[2048];
    EXPECT_TRUE(rclone_remote_path(L"gdrive", L"", path, _countof(path)), "Remote root");
    EXPECT_WSTR_EQ(path, L"gdrive:", "The remote's root is \"<remote>:\"");
    EXPECT_TRUE(rclone_remote_path(L"My Drive", L"\\a b\\\u65e5\u672c\\c.txt", path, _countof(path)), "Subpath");
    EXPECT_WSTR_EQ(path, L"My Drive:a b/\u65e5\u672c/c.txt", "Components joined with '/'");
    EXPECT_TRUE(rclone_remote_path(L"rr", L"\\\\a\\\\b\\", path, _countof(path)), "Doubled separators");
    EXPECT_WSTR_EQ(path, L"rr:a/b", "Empty components dropped");
    EXPECT_TRUE(rclone_remote_path(L"\u010de\u0161tina", L"\\x", path, _countof(path)), "Non-ASCII remote name");

    static const struct { const WCHAR* remote; const WCHAR* sub; const char* what; } refused[] = {
        {L":s3", L"", "An on-the-fly backend"},
        {L"s3,provider=x", L"", "Connection-string options"},
        {L"a:b", L"", "A colon in the remote name"},
        {L"-x", L"", "A leading dash would be an option"},
        {L" x", L"", "A leading space"},
        {L"x ", L"", "A trailing space"},
        {L"a/b", L"", "A separator in the remote name"},
        {L"", L"", "An empty remote name"},
        {L"r", L"\\..\\x", "A parent folder component"},
        {L"r", L"\\a\\.", "A current folder component"},
        {L"r", L"\\a\\. .", "Dots and spaces only"},
        {L"r", L"\\a/b", "A forward slash inside a component"},
        {L"r", L"\\bad\xD800surrogate", "Invalid UTF-16"},
    };
    for (size_t i = 0; i < _countof(refused); ++i) {
        EXPECT_TRUE(!rclone_remote_path(refused[i].remote, refused[i].sub, path, _countof(path)) && path[0] == L'\0',
                    refused[i].what);
    }
    EXPECT_TRUE(!rclone_remote_path(L"rr", L"\\abcdefgh", path, 8), "No room");
}

/* Hints about stray whitespace and invisible characters in a refused password */
static void test_describe_password(void) {
    WCHAR hint[384];
    EXPECT_TRUE(!rclone_describe_password(L"0123456789abcdef", hint, _countof(hint)) && hint[0] == L'\0',
                "Plain password: nothing to report");
    EXPECT_TRUE(!rclone_describe_password(L"correct horse battery staple", hint, _countof(hint)),
                "Inner ordinary spaces of a passphrase are not reported");
    EXPECT_TRUE(!rclone_describe_password(L"p\u00e4ss\u65e5\u672c", hint, _countof(hint)), "Non-ASCII letters are fine");
    EXPECT_TRUE(!rclone_describe_password(L"", hint, _countof(hint)) && !rclone_describe_password(NULL, hint, _countof(hint)),
                "Empty and NULL passwords");
    EXPECT_TRUE(rclone_describe_password(L"0123abcd ", hint, _countof(hint)), "Trailing space reported");
    EXPECT_WSTR_EQ(hint, L"ends with a space", "Trailing space");
    rclone_describe_password(L"\tab\ncd\u00a0", hint, _countof(hint));
    EXPECT_WSTR_EQ(hint, L"starts with a tab; ends with a non-breaking space; contains a line break",
                   "Leading tab, inner line feed, trailing no-break space");
    rclone_describe_password(L"ab\u200bcd\aef\u3000gh\tij", hint, _countof(hint));
    EXPECT_WSTR_EQ(hint,
                   L"contains a tab; contains a control character; contains an unusual space character; "
                   L"contains an invisible character (such as a zero-width space)",
                   "Inner tab, bell, ideographic space and zero-width space");
    WCHAR tiny[8];
    EXPECT_TRUE(rclone_describe_password(L" x ", tiny, _countof(tiny)) && wcslen(tiny) < _countof(tiny),
                "Truncated to a small buffer");
}

/* The command line: global options first, the configuration file quoted, nothing else */
static void test_exec_arguments_and_environment(void) {
    RcloneCommandOutput out;
    RcloneResult res = run_fake(L"cat -- fk:args", ACCESS(L"C:\\conf dir\\rclone.conf", NULL, NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK, "Argument probe ran");
    EXPECT_TRUE(strcmp(out.output, "--config|C:\\conf dir\\rclone.conf|--ask-password=false|--use-json-log|cat|--|fk:args|") == 0,
                "--config, --ask-password=false and --use-json-log come first");
    rclone_free_command_output(&out);
    res = run_fake(L"cat -- fk:args", ACCESS(NULL, NULL, NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strcmp(out.output, "--ask-password=false|--use-json-log|cat|--|fk:args|") == 0,
                "Without a configuration path rclone looks for its own");
    rclone_free_command_output(&out);

    /* The plugin's settings: fixed options only, after the global ones */
    static RcloneOptions all;
    memset(&all, 0, sizeof(all));
    all.server_modtime       = TRUE;
    all.connect_timeout_s    = 10;
    all.low_level_retries    = 0;
    all.drive_skip_gdocs     = TRUE;
    all.drive_skip_shortcuts = TRUE;
    all.drive_shared_with_me = TRUE;
    all.drive_trashed_only   = TRUE;
    wcscpy_s(all.drive_export_formats, _countof(all.drive_export_formats), L"docx,pdf");
    RcloneAccess with_options = {L"C:\\c.conf", NULL, NULL, &all};
    res = run_fake(L"lsjson -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK &&
                    strcmp(out.output, "--config|C:\\c.conf|--ask-password=false|--use-json-log|--use-server-modtime|"
                                       "--contimeout|10s|--low-level-retries|0|--drive-skip-gdocs|--drive-skip-shortcuts|"
                                       "--drive-shared-with-me|--drive-trashed-only|--drive-export-formats|docx,pdf|"
                                       "lsjson|--|fk:args|") == 0,
                "Every setting as its one option");
    rclone_free_command_output(&out);
    static RcloneOptions none;
    memset(&none, 0, sizeof(none));
    none.low_level_retries   = -1;
    with_options.options     = &none;
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK &&
                    strcmp(out.output, "--config|C:\\c.conf|--ask-password=false|--use-json-log|cat|--|fk:args|") == 0,
                "No setting, no option");
    rclone_free_command_output(&out);
    all.no_modtime = TRUE;
    with_options.options = &all;
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strstr(out.output, "--use-server-modtime") == NULL,
                "NoModTime wins over ServerModTime");
    rclone_free_command_output(&out);
    wcscpy_s(all.drive_export_formats, _countof(all.drive_export_formats), L"docx --config=x");
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "Export formats with anything but letters, digits and ',' never reach rclone");
    rclone_free_command_output(&out);
    all.drive_export_formats[0] = L'\0';

    /* As of a time: both backends' options, the time exactly as "YYYY-MM-DDTHH:MM:SS.mmm999999Z" */
    static RcloneOptions as_of;
    memset(&as_of, 0, sizeof(as_of));
    as_of.low_level_retries = -1;
    wcscpy_s(as_of.version_at, _countof(as_of.version_at), L"2026-12-01T11:00:00.250999999Z");
    with_options.options = &as_of;
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK &&
                    strcmp(out.output, "--config|C:\\c.conf|--ask-password=false|--use-json-log|--s3-version-at|"
                                       "2026-12-01T11:00:00.250999999Z|--b2-version-at|2026-12-01T11:00:00.250999999Z|"
                                       "cat|--|fk:args|") == 0,
                "VersionAt: --s3-version-at and --b2-version-at");
    rclone_free_command_output(&out);
    as_of.versions = TRUE;
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "Versions and a time together never reach rclone (it refuses them)");
    rclone_free_command_output(&out);
    as_of.version_at[0] = L'\0';
    res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strstr(out.output, "|--use-json-log|--s3-versions|--b2-versions|cat|") != NULL,
                "Versions: --s3-versions and --b2-versions");
    rclone_free_command_output(&out);
    as_of.versions = FALSE;
    static const WCHAR* const bad_times[] = {L"2026-12-01 11:00:00", L"2026-12-01T11:00:00Z",
                                             L"2026-12-01T11:00:00.000Z", L"2026-12-01T11:00:00.0009999990Z",
                                             L"2026-12-01T11:00:0x.000999999Z", L"2026-12-01T11:00:00.000999998Z",
                                             L"2026-12-01T11:00Z --x"};
    for (size_t i = 0; i < _countof(bad_times); ++i) {
        wcsncpy_s(as_of.version_at, _countof(as_of.version_at), bad_times[i], _TRUNCATE);
        res = run_fake(L"cat -- fk:args", &with_options, NULL, &out);
        EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "Any other time never reaches rclone");
        rclone_free_command_output(&out);
    }
    with_options.options = &all;

    /* NoModTime is an option of lsjson, also for --stat */
    WCHAR runs_log[MAX_PATH], err[512];
    swprintf_s(runs_log, MAX_PATH, L"%ls\\runs_nomodtime.log", g_test_dir);
    DeleteFileW(runs_log);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", runs_log);
    WIN32_FIND_DATAW* items = NULL;
    size_t count = 0;
    WIN32_FIND_DATAW fd;
    EXPECT_TRUE(rclone_list_folder(g_fake, &with_options, L"fk", L"\\list", NULL, &items, &count, err, _countof(err)) ==
                        RCLONE_OK &&
                    rclone_stat(g_fake, &with_options, L"fk", L"\\ok", NULL, &fd, err, _countof(err)) == RCLONE_OK,
                "A listing and a stat with NoModTime");
    free(items);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", NULL);
    EXPECT_TRUE(file_contains(runs_log, "|lsjson|--no-modtime|--no-mimetype|--|fk:list") &&
                    file_contains(runs_log, "|lsjson|--stat|--no-modtime|--no-mimetype|--|fk:ok"),
                "lsjson --no-modtime, after the subcommand");
    DeleteFileW(runs_log);

    /* Every inherited RCLONE_* variable is dropped; the password goes into the environment */
    SetEnvironmentVariableW(L"RCLONE_CONFIG_PASS", L"parent_secret");
    SetEnvironmentVariableW(L"RCLONE_PASSWORD_COMMAND", L"parent_command");
    SetEnvironmentVariableW(L"RCLONE_CONFIG_STRAY_TYPE", L"local");
    SetEnvironmentVariableW(L"TCRB_TEST_MARKER", L"inherited");
    res = run_fake(L"cat -- fk:env", ACCESS(NULL, NULL, NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strcmp(out.output, "[-][-][-][inherited]") == 0,
                "Inherited RCLONE_* variables never reach rclone; others do");
    rclone_free_command_output(&out);
    res = run_fake(L"cat -- fk:env", ACCESS(NULL, L"p@ss w0rd \"q\" 100%", NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strcmp(out.output, "[p@ss w0rd \"q\" 100%][-][-][inherited]") == 0,
                "The password reaches rclone verbatim as RCLONE_CONFIG_PASS");
    rclone_free_command_output(&out);
    res = run_fake(L"cat -- fk:env", ACCESS(NULL, NULL, L"\"C:\\x y\\pw.exe\" --name a"), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strcmp(out.output, "[-][\"C:\\x y\\pw.exe\" --name a][-][inherited]") == 0,
                "The password command reaches rclone as RCLONE_PASSWORD_COMMAND");
    rclone_free_command_output(&out);
    SetEnvironmentVariableW(L"RCLONE_CONFIG_PASS", NULL);
    SetEnvironmentVariableW(L"RCLONE_PASSWORD_COMMAND", NULL);
    SetEnvironmentVariableW(L"RCLONE_CONFIG_STRAY_TYPE", NULL);
    SetEnvironmentVariableW(L"TCRB_TEST_MARKER", NULL);

    /* rclone runs in its own folder, never in Total Commander's current one */
    WCHAR old_cwd[MAX_PATH], temp[MAX_PATH], expected[MAX_PATH * 3];
    GetCurrentDirectoryW(MAX_PATH, old_cwd);
    GetTempPathW(MAX_PATH, temp);
    SetCurrentDirectoryW(temp);
    res = run_fake(L"cat -- fk:cwd", ACCESS(NULL, NULL, NULL), NULL, &out);
    SetCurrentDirectoryW(old_cwd);
    WideCharToMultiByte(CP_ACP, 0, g_test_dir, -1, (char*)expected, (int)sizeof(expected), NULL, NULL);
    EXPECT_TRUE(res == RCLONE_OK && _stricmp(out.output, (const char*)expected) == 0, "rclone runs in its own folder");
    rclone_free_command_output(&out);
}

/* How rclone's exit codes and JSON log become results and messages */
static void test_exec_results(void) {
    static const struct { const WCHAR* args; RcloneResult expected; const WCHAR* message; const char* what; } cases[] = {
        {L"cat -- fk:ok", RCLONE_OK, L"", "Success"},
        {L"lsjson -- fk:missing", RCLONE_ERR_PATH_NOT_FOUND, L"error listing: directory not found", "Exit code 3"},
        {L"cat -- fk:nofile", RCLONE_ERR_PATH_NOT_FOUND, L"file not found", "Exit code 4"},
        {L"cat -- fk:fail", RCLONE_ERR_CLI_FAILED, L"Failed to cat: permission denied", "An error is preferred to a notice"},
        {L"cat -- fk:plainfail", RCLONE_ERR_CLI_FAILED, L"2026/12/21 10:00:00 Fatal error: something odd",
         "Plain text when there is no JSON log"},
        {L"cat -- x:a", RCLONE_ERR_PATH_NOT_FOUND, L"Failed to create file system for \"x:\": didn't find section in config file (\"x\")",
         "An unknown remote"},
    };
    RcloneCommandOutput out;
    for (size_t i = 0; i < _countof(cases); ++i) {
        RcloneResult res = run_fake(cases[i].args, ACCESS(NULL, NULL, NULL), NULL, &out);
        EXPECT_TRUE(res == cases[i].expected, cases[i].what);
        EXPECT_WSTR_EQ(out.error_message, cases[i].message, cases[i].what);
        rclone_free_command_output(&out);
    }

    /* An encrypted configuration */
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", L"right one");
    RcloneResult res = run_fake(L"cat -- fk:ok", ACCESS(NULL, NULL, NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_PASSWORD_NEEDED && wcsstr(out.error_message, L"not allowed to ask for password"),
                "No password: rclone needs one");
    rclone_free_command_output(&out);
    res = run_fake(L"cat -- fk:ok", ACCESS(NULL, L"wrong", NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_WRONG_PASSWORD && wcsstr(out.error_message, L"unable to decrypt configuration"),
                "A wrong password");
    rclone_free_command_output(&out);
    res = run_fake(L"cat -- fk:ok", ACCESS(NULL, L"right one", NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && strcmp(out.output, "hello") == 0, "The right password");
    rclone_free_command_output(&out);
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);
}

static int g_cancel_polls = 0;
static BOOL cancel_after_first_poll(void* ctx) {
    (void)ctx;
    g_cancel_polls++;
    return TRUE;
}

/* Timeout, cancellation and spawn / argument failures */
static void test_exec_limits_and_failures(void) {
    RcloneCommandOutput out;
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.timeout_ms = 400;
    ULONGLONG t0 = GetTickCount64();
    RcloneResult res = run_fake(L"cat -- fk:hang", ACCESS(NULL, NULL, NULL), &opts, &out);
    EXPECT_TRUE(res == RCLONE_ERR_TIMEOUT && GetTickCount64() - t0 < 4000, "A hanging rclone hits the timeout promptly");
    rclone_free_command_output(&out);

    memset(&opts, 0, sizeof(opts));
    opts.cancel_proc = cancel_after_first_poll;
    g_cancel_polls   = 0;
    t0 = GetTickCount64();
    res = run_fake(L"cat -- fk:hang", ACCESS(NULL, NULL, NULL), &opts, &out);
    EXPECT_TRUE(res == RCLONE_ERR_CANCELLED && g_cancel_polls >= 1 && GetTickCount64() - t0 < 4000,
                "The cancellation callback ends rclone promptly");
    rclone_free_command_output(&out);

    res = rclone_exec_command(L"C:\\no\\such\\dir\\rclone.exe", NULL, L"version", NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_SPAWN_FAILED && out.output == NULL &&
                    wcsstr(out.error_message, L"Cannot start C:\\no\\such\\dir\\rclone.exe") != NULL &&
                    wcsstr(out.error_message, L"(Windows error ") != NULL,
                "A spawn failure names the binary and the Windows error");

    /* Files that exist but are no Windows program are refused before CreateProcessW */
    WCHAR not_exe[MAX_PATH], dest[MAX_PATH], err_text[512];
    swprintf_s(not_exe, MAX_PATH, L"%ls\\rclone_test_not_a_program.exe", g_test_dir);
    swprintf_s(dest, MAX_PATH, L"%ls\\not_a_program.out", g_test_dir);
    EXPECT_TRUE(write_text_file(not_exe, "MZ not a program"), "Create a fake rclone.exe");
    res = rclone_exec_command(not_exe, NULL, L"version", NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_SPAWN_FAILED && wcsstr(out.error_message, L"not a Windows program") != NULL,
                "A file that is no Windows program is refused with its path");
    DeleteFileW(dest);
    res = rclone_copy_file(not_exe, ACCESS(NULL, NULL, NULL), L"fk", L"\\ok", dest, FALSE, FALSE, NULL, 0, NULL, NULL,
                           err_text, _countof(err_text));
    EXPECT_TRUE(res == RCLONE_ERR_SPAWN_FAILED && wcsstr(err_text, L"not a Windows program") != NULL &&
                    GetFileAttributesW(dest) == INVALID_FILE_ATTRIBUTES,
                "rclone_copy_file refuses it too and writes nothing");
    DeleteFileW(not_exe);

    res = rclone_exec_command(L"rclone.exe", NULL, L"version", NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_SPAWN_FAILED, "Bare executable names are refused (no current-directory search)");
    res = rclone_exec_command(NULL, NULL, L"version", NULL, &out);
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "NULL executable");
    res = rclone_exec_command(g_fake, NULL, L"version", NULL, NULL);
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "NULL result");

    WCHAR* huge = (WCHAR*)calloc(40000, sizeof(WCHAR));
    EXPECT_TRUE(huge != NULL, "Allocate");
    wmemset(huge, L'x', 39999);
    res = rclone_exec_command(g_fake, NULL, huge, NULL, &out);
    free(huge);
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "Command line above the CreateProcess limit");
    rclone_free_command_output(&out);
    rclone_free_command_output(NULL);
}

/* `rclone version`: the version of its first line, and refusing what is not rclone */
static void test_read_version(void) {
    unsigned version = 0;
    WCHAR err[512];
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_OK &&
                    version == RCLONE_VERSION(1, 75, 1),
                "rclone v1.75.1");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", L"1.76.0-beta.9001.abcdef");
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_OK &&
                    version == RCLONE_VERSION(1, 76, 0),
                "A beta's suffix is ignored");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", L"1.75.0");
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_OK &&
                    version < RCLONE_MIN_VERSION,
                "An older version is read as such");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", L"1.75.1");
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_OK &&
                    version == RCLONE_MIN_VERSION,
                "1.75.1 is the oldest the plugin takes");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", L"1.x");
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_ERR_JSON_PARSE &&
                    wcscmp(err, L"rclone v1.x") == 0,
                "A version that is no number is refused with the line it printed");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", NULL);
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION_TEXT", L"1");
    EXPECT_TRUE(rclone_read_version(g_fake, NULL, &version, err, _countof(err)) == RCLONE_ERR_JSON_PARSE &&
                    wcscmp(err, L"Something else entirely") == 0,
                "Another program's output is refused");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION_TEXT", NULL);
}

/* `rclone listremotes --json`: the configuration file's remotes that the plugin can name */
static void test_list_remotes(void) {
    WIN32_FIND_DATAW* items = NULL;
    size_t count = 0;
    WCHAR err[512];
    RcloneResult res = rclone_list_remotes(g_fake, ACCESS(NULL, NULL, NULL), NULL, &items, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 3, "Three remotes: one from the environment and an unusable name left out");
    if (items != NULL && count == 3) {
        EXPECT_WSTR_EQ(items[0].cFileName, L"fk", "rclone's order");
        EXPECT_WSTR_EQ(items[1].cFileName, L"My Drive", "A name with a space");
        EXPECT_WSTR_EQ(items[2].cFileName, L"\u010de\u0161tina", "A non-ASCII name");
        EXPECT_TRUE((items[0].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && is_unknown_time(items[0].ftLastWriteTime),
                    "Remotes are folders without a date");
    }
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */

    SetEnvironmentVariableW(L"FAKE_RCLONE_REMOTES", L"garbage");
    res = rclone_list_remotes(g_fake, ACCESS(NULL, NULL, NULL), NULL, &items, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_JSON_PARSE && items == NULL && count == 0, "Not JSON: refused");
    SetEnvironmentVariableW(L"FAKE_RCLONE_REMOTES", NULL);

    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", L"pw");
    res = rclone_list_remotes(g_fake, ACCESS(NULL, NULL, NULL), NULL, &items, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_PASSWORD_NEEDED && items == NULL, "An encrypted configuration needs its password");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);
}

/* A remote's type from `rclone listremotes --json` */
static void test_remote_type(void) {
    WCHAR type[RCLONE_WORD_CHARS], err[512];
    EXPECT_TRUE(rclone_remote_type(g_fake, ACCESS(NULL, NULL, NULL), NULL, L"My Drive", type, err, _countof(err)) ==
                        RCLONE_OK && wcscmp(type, L"drive") == 0,
                "The type of a remote");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"s3");
    EXPECT_TRUE(rclone_remote_type(g_fake, ACCESS(NULL, NULL, NULL), NULL, L"fk", type, err, _countof(err)) ==
                        RCLONE_OK && wcscmp(type, L"s3") == 0,
                "...as rclone reports it");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"S3 x");
    EXPECT_TRUE(rclone_remote_type(g_fake, ACCESS(NULL, NULL, NULL), NULL, L"fk", type, err, _countof(err)) ==
                        RCLONE_ERR_JSON_PARSE && type[0] == L'\0',
                "A type that is not lower case letters and digits is refused");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
    EXPECT_TRUE(rclone_remote_type(g_fake, ACCESS(NULL, NULL, NULL), NULL, L"fromenv", type, err, _countof(err)) ==
                        RCLONE_ERR_PATH_NOT_FOUND && wcsstr(err, L"fromenv") != NULL,
                "A remote not from the file is not there");
    EXPECT_TRUE(rclone_remote_type(g_fake, ACCESS(NULL, NULL, NULL), NULL, L":s3", type, err, _countof(err)) ==
                    RCLONE_ERR_INVALID_ARG,
                "An unusable remote name is refused before rclone runs");
}

/* Through aliases and crypt remotes to what they store on, and to the bucket there */
static void test_storage_of(void) {
    static const RcloneRemoteInfo list[] = {
        {L"s3", L"s3", L"", FALSE, L"", L""},
        {L"b2", L"b2", L"", FALSE, L"", L""},
        {L"crypt", L"crypt", L"s3:bkt/enc", FALSE, L"s3", L""},
        {L"alias", L"alias", L"s3:/bkt", FALSE, L"s3", L""},
        {L"deep", L"crypt", L"alias:enc/x", FALSE, L"alias", L""},
        {L"twice", L"alias", L"crypt:dir", FALSE, L"crypt", L""},
        {L"root", L"crypt", L"b2:", FALSE, L"b2", L""},
        {L"below", L"alias", L"root:dir", FALSE, L"root", L""},
        {L"cut", L"alias", L"s3:", TRUE, L"s3", L""},
        {L"over cut", L"crypt", L"cut:sub", FALSE, L"cut", L""},
        {L"cut over", L"crypt", L"crypt:", TRUE, L"crypt", L""},
        {L"fly", L"crypt", L":s3:", TRUE, L"", L""},
        {L"local", L"crypt", L"C:/data", FALSE, L"", L""},
        {L"chunks", L"chunker", L"s3:bkt", FALSE, L"s3", L""},
        {L"over chunks", L"crypt", L"chunks:x", FALSE, L"chunks", L""},
        {L"loop", L"crypt", L"pool:", FALSE, L"pool", L""},
        {L"pool", L"alias", L"loop:", FALSE, L"loop", L""},
        {L"missing", L"crypt", L"nothing:x", FALSE, L"nothing", L""},
        {L"unset", L"crypt", L"", FALSE, L"", L""},
    };
    static const struct {
        const WCHAR *remote, *name, *type, *bucket;
    } known[] = {
        {L"s3", L"s3", L"s3", L""},           {L"crypt", L"s3", L"s3", L"bkt"},
        {L"deep", L"s3", L"s3", L"bkt"},      {L"twice", L"s3", L"s3", L"bkt"},
        {L"root", L"b2", L"b2", L""},         {L"below", L"b2", L"b2", L""},
        {L"over cut", L"s3", L"s3", L""},     {L"cut over", L"s3", L"s3", L"bkt"},
        {L"fly", L"", L"s3", L""},            {L"local", L"", L"local", L""},
        {L"over chunks", L"chunks", L"chunker", L"x"},
    };
    RcloneStorage out;
    for (size_t i = 0; i < _countof(known); ++i) {
        EXPECT_TRUE(rclone_storage_of(list, _countof(list), known[i].remote, &out) &&
                        wcscmp(out.name, known[i].name) == 0 && wcscmp(out.type, known[i].type) == 0 &&
                        wcscmp(out.bucket, known[i].bucket) == 0,
                    "What a remote stores on");
    }
    static const WCHAR* const unknown[] = {L"loop", L"missing", L"unset", L"other"};
    for (size_t i = 0; i < _countof(unknown); ++i) {
        EXPECT_TRUE(!rclone_storage_of(list, _countof(list), unknown[i], &out) && out.type[0] == L'\0',
                    "A loop, or a remote that is not there: not known");
    }
}

/*
 * `rclone backend versioning -- <remote>:<bucket>`: read only. With one more argument the same
 * command would set versioning; fake_rclone prints VERSIONING SET for anything after the target.
 */
static void test_bucket_versioning(void) {
    WCHAR status[RCLONE_WORD_CHARS], err[512], runs_log[MAX_PATH];
    swprintf_s(runs_log, MAX_PATH, L"%ls\\runs_versioning.log", g_test_dir);
    DeleteFileW(runs_log);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", runs_log);
    static RcloneOptions as_of;
    memset(&as_of, 0, sizeof(as_of));
    as_of.low_level_retries = -1;
    wcscpy_s(as_of.version_at, _countof(as_of.version_at), L"2026-12-01T11:00:00.000999999Z");
    RcloneAccess access = {L"C:\\c.conf", NULL, NULL, &as_of};
    EXPECT_TRUE(rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"ver-on", status, err, _countof(err)) ==
                        RCLONE_OK && wcscmp(status, L"Enabled") == 0,
                "Versioning enabled (rclone's quotes removed)");
    EXPECT_TRUE(rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"ver-off", status, err, _countof(err)) ==
                        RCLONE_OK && wcscmp(status, L"Unversioned") == 0,
                "Never enabled");
    EXPECT_TRUE(rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"denied", status, err, _countof(err)) ==
                        RCLONE_ERR_CLI_FAILED && wcsstr(err, L"AccessDenied") != NULL && status[0] == L'\0',
                "rclone's error when it cannot be read");
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", NULL);
    EXPECT_TRUE(file_contains(runs_log, "--config|C:\\c.conf|--ask-password=false|--use-json-log|backend|versioning|--|"
                                        "fk:ver-on\n") &&
                    !file_contains(runs_log, "version-at") && !file_contains(runs_log, "VERSIONING SET"),
                "Exactly `backend versioning -- fk:<bucket>`: nothing after the bucket, no VersionAt");
    DeleteFileW(runs_log);
    EXPECT_TRUE(rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"a\\b", status, err, _countof(err)) ==
                        RCLONE_ERR_INVALID_ARG &&
                    rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"", status, err, _countof(err)) ==
                        RCLONE_ERR_INVALID_ARG &&
                    rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"..", status, err, _countof(err)) ==
                        RCLONE_ERR_INVALID_ARG &&
                    rclone_bucket_versioning(g_fake, &access, NULL, L"x:y", L"b", status, err, _countof(err)) ==
                        RCLONE_ERR_INVALID_ARG,
                "A bucket is one usable component of a usable remote");
    /* A bucket named like an argument still is the one argument after "--" */
    EXPECT_TRUE(rclone_bucket_versioning(g_fake, &access, NULL, L"fk", L"x \"Suspended", status, err, _countof(err)) ==
                    RCLONE_ERR_CLI_FAILED,
                "A bucket name with a quote and a space stays one argument");
}

/*
 * `rclone lsjson --s3-versions --b2-versions` of the file's folder: the file's versions only, the
 * server's times, never with a time to show the remote as of (rclone refuses both)
 */
static void test_list_versions(void) {
    WCHAR err[512], runs_log[MAX_PATH];
    swprintf_s(runs_log, MAX_PATH, L"%ls\\runs_versions.log", g_test_dir);
    DeleteFileW(runs_log);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", runs_log);
    static RcloneOptions as_of;
    memset(&as_of, 0, sizeof(as_of));
    as_of.low_level_retries = -1;
    wcscpy_s(as_of.version_at, _countof(as_of.version_at), L"2026-12-01T11:00:00.000999999Z");
    RcloneAccess access = {L"C:\\c.conf", NULL, NULL, &as_of};
    RcloneVersion* v    = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"report.docx", FALSE, NULL, &v, &count, err,
                                            _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 3 && v != NULL, "The latest and two earlier versions; other files and a "
                                                             "folder named like a version left out");
    EXPECT_TRUE(wcscmp(v[0].find.cFileName, L"report.docx") == 0 && v[0].ticks == 0 && v[0].find.nFileSizeLow == 5,
                "The latest: its own name, no version time");
    EXPECT_TRUE(wcscmp(v[1].find.cFileName, L"report.docx") == 0 && v[1].find.nFileSizeLow == 4 &&
                    v[1].ticks == utc_ticks(2026, 12, 1, 12, 0, 0, 250),
                "An earlier version: the file's name, the time from rclone's name to the millisecond");
    EXPECT_TRUE(v[2].ticks == utc_ticks(2026, 7, 1, 9, 0, 0, 0) && v[2].find.nFileSizeLow == 3, "...and an older one");
    free(v);
    v = NULL; /* /analyze (C6001) does not know the next call writes it */
    EXPECT_TRUE(file_contains(runs_log, "--config|C:\\c.conf|--ask-password=false|--use-json-log|--use-server-modtime|"
                                        "--s3-versions|--b2-versions|lsjson|--no-mimetype|--|fk:vers\n") &&
                    !file_contains(runs_log, "version-at"),
                "Exactly lsjson --s3-versions --b2-versions of the folder, server times, no time to show it as of");
    as_of.no_modtime = TRUE;
    res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"other.txt", FALSE, NULL, &v, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 3 && v[0].ticks == utc_ticks(2026, 6, 1, 0, 0, 0, 0) &&
                    v[0].find.nFileSizeLow == 0 && v[1].ticks == utc_ticks(2026, 12, 1, 12, 0, 0, 250) &&
                    v[2].ticks == 0,
                "Another file's versions, an empty one too, in rclone's order");
    free(v);
    v = NULL;
    EXPECT_TRUE(file_contains(runs_log, "--use-json-log|--s3-versions|--b2-versions|lsjson|--no-modtime|--no-mimetype|"
                                        "--|fk:vers\n"),
                "NoModTime: no time at all, not the server's");
    res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"none.txt", FALSE, NULL, &v, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 0 && v == NULL, "A file without versions there: none");

    /* Deletion markers: what a listing with --s3-version-deleted adds, earlier versions of size 0 */
    as_of.no_modtime = FALSE;
    res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"report.docx", TRUE, NULL, &v, &count, err,
                               _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 4 && !v[0].deleted && !v[1].deleted && !v[2].deleted && v[3].deleted &&
                    v[3].ticks == utc_ticks(2026, 11, 20, 0, 0, 0, 0) && wcscmp(v[3].find.cFileName, L"report.docx") == 0,
                "With deletion markers: the file's marker appended, after its versions");
    free(v);
    v = NULL;
    EXPECT_TRUE(file_contains(runs_log, "--use-server-modtime|--s3-versions|--b2-versions|--s3-version-deleted|lsjson|"
                                        "--no-mimetype|--|fk:vers\n"),
                "...read with --s3-version-deleted, never as of a time");
    res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"other.txt", TRUE, NULL, &v, &count, err,
                               _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 3 && !v[0].deleted && !v[1].deleted && !v[2].deleted,
                "An empty version listed without markers too is no marker");
    free(v);
    v = NULL;

    /* A whole folder: each file's versions under its own name, and its folders */
    res = rclone_list_versions(g_fake, &access, L"fk", L"\\vers", NULL, TRUE, NULL, &v, &count, err, _countof(err));
    size_t gone = 0, markers = 0, dirs = 0;
    for (size_t i = 0; res == RCLONE_OK && i < count; ++i) {
        if (wcscmp(v[i].find.cFileName, L"gone.txt") == 0 && v[i].ticks != 0) gone++;
        if (v[i].deleted) markers++;
        if (v[i].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) dirs++;
    }
    EXPECT_TRUE(res == RCLONE_OK && count == 12 && gone == 3 && markers == 2 && dirs == 2,
                "The folder's 12 entries: gone.txt's two versions and marker, 2 markers in all, 2 folders");
    free(v);
    v = NULL;

    /* --s3-version-deleted only with --s3-versions */
    static RcloneOptions markers_only;
    memset(&markers_only, 0, sizeof(markers_only));
    markers_only.low_level_retries = -1;
    markers_only.versions_deleted  = TRUE;
    RcloneAccess markers_access    = {NULL, NULL, NULL, &markers_only};
    WIN32_FIND_DATAW* items        = NULL;
    EXPECT_TRUE(rclone_list_folder(g_fake, &markers_access, L"fk", L"\\vers", NULL, &items, &count, err,
                                   _countof(err)) == RCLONE_ERR_INVALID_ARG && items == NULL,
                "Deletion markers are never asked for outside a listing of versions");
    EXPECT_TRUE(rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"a\\b", FALSE, NULL, &v, &count, err,
                                     _countof(err)) == RCLONE_ERR_INVALID_ARG &&
                    rclone_list_versions(g_fake, &access, L"fk", L"\\vers", L"", FALSE, NULL, &v, &count, err,
                                         _countof(err)) == RCLONE_ERR_INVALID_ARG &&
                    rclone_list_versions(g_fake, &access, L"fk", L"\\..", L"x", FALSE, NULL, &v, &count, err,
                                         _countof(err)) == RCLONE_ERR_INVALID_ARG,
                "A file name is one component, the folder a usable path");
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", NULL);
    DeleteFileW(runs_log);
}

/* `rclone lsjson`: read line by line, strictly */
static void test_list_folder(void) {
    WIN32_FIND_DATAW* items = NULL;
    size_t count = 0;
    WCHAR err[512];
    RcloneResult res = rclone_list_folder(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\list", NULL, &items, &count, err,
                                          _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 5, "Five entries: '..' and a name with a backslash left out");
    const WIN32_FIND_DATAW* e = find_entry(items, count, L"dir");
    EXPECT_TRUE(e && (e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (e->dwFileAttributes & FILE_ATTRIBUTE_READONLY) &&
                    e->nFileSizeLow == 0 && e->nFileSizeHigh == 0,
                "A folder, read-only, size 0");
    EXPECT_TRUE(ft_u64(e->ftLastWriteTime) == utc_ticks(2026, 12, 20, 8, 30, 0, 0) + 1234567,
                "Nanoseconds kept to 100 ns, offset applied");
    e = find_entry(items, count, L"a.txt");
    EXPECT_TRUE(e && !(e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && e->nFileSizeLow == 5 &&
                    ft_u64(e->ftLastWriteTime) == utc_ticks(2026, 12, 20, 8, 30, 0, 500),
                "A file with its size and time");
    e = find_entry(items, count, L"doc");
    EXPECT_TRUE(e && e->nFileSizeLow == 0 && e->nFileSizeHigh == 0, "Size -1 (unknown) is shown as 0");
    e = find_entry(items, count, L"\u65e5\u672c \"q\".txt");
    EXPECT_TRUE(e && e->nFileSizeLow == 7 && is_unknown_time(e->ftLastWriteTime),
                "JSON escapes decoded; an unreadable time is 'no date'");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */

    res = rclone_list_folder(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\list-empty", NULL, &items, &count, err,
                             _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 0, "An empty folder");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */
    res = rclone_list_folder(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\list-many", NULL, &items, &count, err,
                             _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && count == 50000 && items != NULL && items[49999].nFileSizeLow == 49999,
                "50000 entries, streamed");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */

    static const struct { const WCHAR* sub; RcloneResult expected; const char* what; } bad[] = {
        {L"\\list-nocomma", RCLONE_ERR_JSON_PARSE, "Two items without a comma"},
        {L"\\list-truncated", RCLONE_ERR_JSON_PARSE, "A listing without its closing bracket"},
        {L"\\list-trailing", RCLONE_ERR_JSON_PARSE, "Text after the closing bracket"},
        {L"\\list-longline", RCLONE_ERR_JSON_PARSE, "A line of 17 MiB"},
        {L"\\missing", RCLONE_ERR_PATH_NOT_FOUND, "A missing folder"},
        {L"\\..\\x", RCLONE_ERR_INVALID_ARG, "A parent folder component never reaches rclone"},
    };
    for (size_t i = 0; i < _countof(bad); ++i) {
        items = (WIN32_FIND_DATAW*)1;
        res = rclone_list_folder(g_fake, ACCESS(NULL, NULL, NULL), L"fk", bad[i].sub, NULL, &items, &count, err,
                                 _countof(err));
        EXPECT_TRUE(res == bad[i].expected && items == NULL && count == 0, bad[i].what);
    }
    res = rclone_list_folder(g_fake, ACCESS(NULL, NULL, NULL), L":local", L"", NULL, &items, &count, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_INVALID_ARG, "An on-the-fly remote never reaches rclone");
}

/* `rclone lsjson --stat` */
static void test_stat(void) {
    WIN32_FIND_DATAW fd;
    WCHAR err[512];
    EXPECT_TRUE(rclone_stat(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"", NULL, &fd, err, _countof(err)) == RCLONE_OK &&
                    (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] == L'\0',
                "The remote's root is a folder");
    EXPECT_TRUE(rclone_stat(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\dir", NULL, &fd, err, _countof(err)) == RCLONE_OK &&
                    (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(fd.cFileName, L"dir") == 0,
                "A folder, pretty-printed as rclone prints it");
    EXPECT_TRUE(rclone_stat(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\dir\\a.txt", NULL, &fd, err, _countof(err)) ==
                        RCLONE_OK &&
                    !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.nFileSizeLow == 5,
                "A file");
    EXPECT_TRUE(rclone_stat(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\missing", NULL, &fd, err, _countof(err)) ==
                    RCLONE_ERR_PATH_NOT_FOUND,
                "Missing");
    EXPECT_TRUE(rclone_stat(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\garbage", NULL, &fd, err, _countof(err)) ==
                    RCLONE_ERR_JSON_PARSE,
                "An object without IsDir is refused");
}

/* `rclone lsjson --stat --metadata [--hash]`, `rclone size` and `rclone about`: read-only, fixed arguments */
static void test_details_size_about(void) {
    WCHAR err[512], runs_log[MAX_PATH];
    swprintf_s(runs_log, MAX_PATH, L"%ls\\runs_details.log", g_test_dir);
    DeleteFileW(runs_log);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", runs_log);
    static char text[RCLONE_DETAILS_BYTES];
    EXPECT_TRUE(rclone_stat_details(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\dir\\a.txt", TRUE, NULL, text,
                                    sizeof(text), err, _countof(err)) == RCLONE_OK,
                "The details of a file");
    EXPECT_TRUE(strstr(text, "Name: a.txt\nType: file\nSize: 5 bytes\nModified: 2026-12-20T09:30:00.5+01:00\n"
                             "MIME type: text/plain\nStorage class: STANDARD\n"
                             "Hash md5: 5d41402abc4b2a76b9719d911017c592\nMetadata:\n  btime: 2026-12-20T08:30:00.5Z\n"
                             "  x-amz-meta-note: line1?line2?gnp.exe\n") == text,
                "...as lines, the stored metadata without its line break and text-reordering character");
    EXPECT_TRUE(file_contains(runs_log, "|lsjson|--stat|--metadata|--hash|--|fk:dir/a.txt\n"), "...exactly that command");
    EXPECT_TRUE(rclone_stat_details(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\dir\\a.txt", FALSE, NULL, text,
                                    sizeof(text), err, _countof(err)) == RCLONE_OK &&
                    strstr(text, "Hash") == NULL && file_contains(runs_log, "|lsjson|--stat|--metadata|--|fk:dir/a.txt\n"),
                "Without hashes: no --hash");
    EXPECT_TRUE(rclone_stat_details(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\garbage", FALSE, NULL, text,
                                    sizeof(text), err, _countof(err)) == RCLONE_ERR_JSON_PARSE &&
                    rclone_stat_details(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\missing", FALSE, NULL, text,
                                        sizeof(text), err, _countof(err)) == RCLONE_ERR_PATH_NOT_FOUND &&
                    rclone_stat_details(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\..", FALSE, NULL, text,
                                        sizeof(text), err, _countof(err)) == RCLONE_ERR_INVALID_ARG,
                "Other output, a missing path and an unusable one");

    RcloneSize size;
    EXPECT_TRUE(rclone_size(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\dir", NULL, &size, err, _countof(err)) ==
                        RCLONE_OK &&
                    size.count == 3 && size.bytes == 12345 && size.sizeless == 1 &&
                    file_contains(runs_log, "|size|--json|--|fk:dir\n"),
                "rclone size --json of a folder");
    EXPECT_TRUE(rclone_size(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\garbage", NULL, &size, err, _countof(err)) ==
                    RCLONE_ERR_JSON_PARSE,
                "...other output refused");
    RcloneExecOptions stop;
    memset(&stop, 0, sizeof(stop));
    stop.timeout_ms = 500;
    ULONGLONG started = GetTickCount64();
    EXPECT_TRUE(rclone_size(g_fake, ACCESS(NULL, NULL, NULL), L"fk", L"\\slowdir", &stop, &size, err, _countof(err)) ==
                        RCLONE_ERR_TIMEOUT &&
                    GetTickCount64() - started < 10000,
                "...a long count ends with the run's limit");

    ListingAbout about;
    EXPECT_TRUE(rclone_about(g_fake, ACCESS(NULL, NULL, NULL), L"fk", NULL, &about, err, _countof(err)) == RCLONE_OK &&
                    about.total == 1099511627776ULL && about.used == 1073741824ULL && about.free == 1098437885952ULL &&
                    about.trashed == LISTING_SIZE_UNKNOWN && about.objects == LISTING_SIZE_UNKNOWN &&
                    file_contains(runs_log, "|about|--json|--|fk:\n"),
                "rclone about --json of the remote, what it does not tell unknown");
    EXPECT_TRUE(rclone_about(g_fake, ACCESS(NULL, NULL, NULL), L":s3", NULL, &about, err, _countof(err)) ==
                    RCLONE_ERR_INVALID_ARG,
                "...never of an on-the-fly remote");
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", NULL);
    DeleteFileW(runs_log);
}

static int g_progress_calls = 0;
static BOOL count_progress(ULONGLONG bytes, void* ctx) {
    (void)bytes;
    (void)ctx;
    g_progress_calls++;
    return FALSE;
}

static BOOL abort_progress(ULONGLONG bytes, void* ctx) {
    (void)bytes;
    (void)ctx;
    return TRUE;
}

/* `rclone cat` into a temporary file that replaces the target only on success */
static void test_copy_file(void) {
    WCHAR dir[MAX_PATH], dest[MAX_PATH], err[512];
    swprintf_s(dir, MAX_PATH, L"%ls\\copy_test", g_test_dir);
    CreateDirectoryW(dir, NULL);
    swprintf_s(dest, MAX_PATH, L"%ls\\out.txt", dir);
    DeleteFileW(dest);
    const RcloneAccess* none = ACCESS(NULL, NULL, NULL);

    FILETIME mtime;
    unsigned long long t = utc_ticks(2026, 12, 20, 8, 30, 0, 500);
    mtime.dwLowDateTime  = (DWORD)t;
    mtime.dwHighDateTime = (DWORD)(t >> 32);
    g_progress_calls = 0;
    RcloneResult res = rclone_copy_file(g_fake, none, L"fk", L"\\dir\\a.txt", dest, FALSE, FALSE, &mtime, 0, count_progress,
                                        NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && file_equals(dest, "hello") && g_progress_calls >= 1, "The file is copied");
    WIN32_FILE_ATTRIBUTE_DATA attr;
    EXPECT_TRUE(GetFileAttributesExW(dest, GetFileExInfoStandard, &attr) && ft_u64(attr.ftLastWriteTime) == t,
                "Its time is applied");
    EXPECT_TRUE(count_partial_files(dir) == 0, "No temporary file left");

    res = rclone_copy_file(g_fake, none, L"fk", L"\\dir\\a.txt", dest, FALSE, FALSE, NULL, 0, NULL, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_LOCAL_WRITE, "An existing target without overwrite is refused before rclone starts");
    res = rclone_copy_file(g_fake, none, L"fk", L"\\empty", dest, TRUE, FALSE, NULL, 0, NULL, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && file_equals(dest, ""), "An empty file replaces the target");
    EXPECT_TRUE(write_text_file(dest, "keep"), "Restore the target");
    res = rclone_copy_file(g_fake, none, L"fk", L"\\empty", dest, TRUE, TRUE, NULL, 0, NULL, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_PATH_NOT_FOUND && file_equals(dest, "keep") && count_partial_files(dir) == 0,
                "Nothing sent for a file listed with data (an object deleted since): the target stays");

    static const struct { const WCHAR* sub; RcloneResult expected; const char* what; } failing[] = {
        {L"\\partial", RCLONE_ERR_CLI_FAILED, "rclone fails after some data"},
        {L"\\missing", RCLONE_ERR_PATH_NOT_FOUND, "A missing file"},
        {L"\\..\\x", RCLONE_ERR_INVALID_ARG, "A parent folder component"},
        {L"", RCLONE_ERR_INVALID_ARG, "The remote's root is no file"},
    };
    for (size_t i = 0; i < _countof(failing); ++i) {
        res = rclone_copy_file(g_fake, none, L"fk", failing[i].sub, dest, TRUE, FALSE, NULL, 0, NULL, NULL, err, _countof(err));
        EXPECT_TRUE(res == failing[i].expected && file_equals(dest, "keep") && count_partial_files(dir) == 0,
                    failing[i].what);
    }

    /* Inactivity timeout: slow but steady is fine, silent is not */
    res = rclone_copy_file(g_fake, none, L"fk", L"\\slow", dest, TRUE, FALSE, NULL, 2500, NULL, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && file_equals(dest, "abc"), "A slow copy that keeps sending is never aborted");
    EXPECT_TRUE(write_text_file(dest, "keep"), "Restore the target");
    res = rclone_copy_file(g_fake, none, L"fk", L"\\hang", dest, TRUE, FALSE, NULL, 500, NULL, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_TIMEOUT && file_equals(dest, "keep") && count_partial_files(dir) == 0,
                "A silent rclone times out; the target stays");
    res = rclone_copy_file(g_fake, none, L"fk", L"\\slow", dest, TRUE, FALSE, NULL, 0, abort_progress, NULL, err, _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_CANCELLED && file_equals(dest, "keep") && count_partial_files(dir) == 0,
                "Cancelled through the progress callback; the target stays");

    /* A refused password never touches the disk */
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", L"pw");
    DeleteFileW(dest);
    res = rclone_copy_file(g_fake, ACCESS(NULL, L"bad", NULL), L"fk", L"\\ok", dest, FALSE, FALSE, NULL, 0, NULL, NULL, err,
                           _countof(err));
    EXPECT_TRUE(res == RCLONE_ERR_WRONG_PASSWORD && GetFileAttributesW(dest) == INVALID_FILE_ATTRIBUTES &&
                    count_partial_files(dir) == 0,
                "A wrong password creates nothing");
    res = rclone_copy_file(g_fake, ACCESS(NULL, L"pw", NULL), L"fk", L"\\ok", dest, FALSE, FALSE, NULL, 0, NULL, NULL, err,
                           _countof(err));
    EXPECT_TRUE(res == RCLONE_OK && file_equals(dest, "hello"), "The right password copies");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);

    DeleteFileW(dest);
    RemoveDirectoryW(dir);
}

static BOOL printed_process_ended(const char* text) {
    unsigned long pid = text ? strtoul(text, NULL, 10) : 0;
    if (pid == 0) return FALSE;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return TRUE;
    BOOL ended = WaitForSingleObject(h, 5000) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ended;
}

/* TRUE when the process still runs a moment later; ends it */
static BOOL end_printed_process(const char* text) {
    unsigned long pid = text ? strtoul(text, NULL, 10) : 0;
    HANDLE h = pid != 0 ? OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, (DWORD)pid) : NULL;
    if (!h) return FALSE;
    BOOL running = WaitForSingleObject(h, 1000) == WAIT_TIMEOUT;
    if (running) TerminateProcess(h, 0);
    CloseHandle(h);
    return running;
}

/*
 * Processes rclone starts (a password command, ssh: fake_rclone's child-* modes start a helper and
 * print its ID) end with it: on a timeout or ESC together with rclone, after a normal exit when
 * rclone leaves them behind. Only what stays after a normal exit with a password command lives on
 * (gpg-agent).
 */
static void test_process_tree_ends(void) {
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.timeout_ms = 3000;
    RcloneCommandOutput out;
    RcloneResult res = run_fake(L"cat -- fk:child-hang", ACCESS(NULL, NULL, NULL), &opts, &out);
    EXPECT_TRUE(res == RCLONE_ERR_TIMEOUT && out.output && out.output[0] >= '1' && out.output[0] <= '9',
                "A hanging rclone that started a helper times out");
    EXPECT_TRUE(printed_process_ended(out.output), "The helper is ended together with rclone");
    rclone_free_command_output(&out);

    memset(&opts, 0, sizeof(opts));
    opts.cancel_proc = cancel_after_first_poll;
    res = run_fake(L"cat -- fk:child-hang", ACCESS(NULL, NULL, NULL), &opts, &out);
    EXPECT_TRUE(res == RCLONE_ERR_CANCELLED, "ESC ends an rclone that started a helper");
    rclone_free_command_output(&out);

    res = run_fake(L"cat -- fk:child-exit", ACCESS(NULL, NULL, NULL), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && printed_process_ended(out.output),
                "A helper rclone leaves behind is ended when rclone has exited");
    rclone_free_command_output(&out);

    res = run_fake(L"cat -- fk:child-exit", ACCESS(NULL, NULL, L"some command"), NULL, &out);
    EXPECT_TRUE(res == RCLONE_OK && end_printed_process(out.output),
                "With a password command, what rclone leaves behind (gpg-agent) lives on");
    rclone_free_command_output(&out);

    memset(&opts, 0, sizeof(opts));
    opts.timeout_ms = 3000;
    res = run_fake(L"cat -- fk:child-hang", ACCESS(NULL, NULL, L"some command"), &opts, &out);
    EXPECT_TRUE(res == RCLONE_ERR_TIMEOUT && printed_process_ended(out.output),
                "A timeout ends the password command's processes too");
    rclone_free_command_output(&out);
}

/*
 * The real rclone (tmp\rclone.exe below the current directory, as build.cmd and the CI workflow
 * run the tests from the repository root) on a local remote, with a plain and an encrypted
 * configuration. Skipped when it is not there.
 */
static void test_live_rclone(void) {
    WCHAR exe[MAX_PATH], cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    swprintf_s(exe, MAX_PATH, L"%ls\\tmp\\rclone.exe", cwd);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        printf("[SKIP] test_live_rclone: no tmp\\rclone.exe\n");
        return;
    }
    unsigned version = 0;
    WCHAR err[512];
    EXPECT_TRUE(rclone_read_version(exe, NULL, &version, err, _countof(err)) == RCLONE_OK && version >= RCLONE_MIN_VERSION,
                "The live rclone is recent enough");

    WCHAR root[MAX_PATH], data[MAX_PATH], sub[MAX_PATH], conf[MAX_PATH], file[MAX_PATH], dest[MAX_PATH];
    swprintf_s(root, MAX_PATH, L"%ls\\live rclone \u00e9", g_test_dir);
    swprintf_s(data, MAX_PATH, L"%ls\\data", root);
    swprintf_s(sub, MAX_PATH, L"%ls\\sub dir", data);
    swprintf_s(conf, MAX_PATH, L"%ls\\conf dir", root);
    CreateDirectoryW(root, NULL);
    CreateDirectoryW(data, NULL);
    CreateDirectoryW(sub, NULL);
    CreateDirectoryW(conf, NULL);
    swprintf_s(file, MAX_PATH, L"%ls\\\u65e5\u672c b.txt", sub);
    EXPECT_TRUE(write_text_file(file, "live data"), "Fixture file");
    swprintf_s(dest, MAX_PATH, L"%ls\\copy.txt", root);
    DeleteFileW(dest);
    WCHAR conf_file[MAX_PATH];
    swprintf_s(conf_file, MAX_PATH, L"%ls\\rclone.conf", conf);
    char conf_text[MAX_PATH * 4], data_utf8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, data, -1, data_utf8, (int)sizeof(data_utf8), NULL, NULL);
    snprintf(conf_text, sizeof(conf_text), "[loc]\ntype = local\n\n[data]\ntype = alias\nremote = loc:%s\n", data_utf8);
    EXPECT_TRUE(write_text_file(conf_file, conf_text), "Configuration file in a folder with a space");

    const RcloneAccess* access = ACCESS(conf_file, NULL, NULL);
    WIN32_FIND_DATAW* items = NULL;
    size_t count = 0;
    EXPECT_TRUE(rclone_list_remotes(exe, access, NULL, &items, &count, err, _countof(err)) == RCLONE_OK && count == 2 && items != NULL &&
                    wcscmp(items[0].cFileName, L"loc") == 0 && wcscmp(items[1].cFileName, L"data") == 0,
                "listremotes --json of the live rclone, in file order");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */
    EXPECT_TRUE(rclone_list_folder(exe, access, L"data", L"", NULL, &items, &count, err, _countof(err)) == RCLONE_OK &&
                    count == 1 && items != NULL && wcscmp(items[0].cFileName, L"sub dir") == 0 &&
                    (items[0].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY),
                "lsjson of the remote's root");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */
    EXPECT_TRUE(rclone_list_folder(exe, access, L"data", L"\\sub dir", NULL, &items, &count, err, _countof(err)) ==
                        RCLONE_OK &&
                    count == 1 && items != NULL && wcscmp(items[0].cFileName, L"\u65e5\u672c b.txt") == 0 &&
                    items[0].nFileSizeLow == 9,
                "lsjson of a folder with a non-ASCII file");
    free(items);
    items = NULL; /* /analyze (C6001) does not know the next call writes it */
    WIN32_FIND_DATAW fd;
    EXPECT_TRUE(rclone_stat(exe, access, L"data", L"\\sub dir\\\u65e5\u672c b.txt", NULL, &fd, err, _countof(err)) ==
                        RCLONE_OK &&
                    !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.nFileSizeLow == 9,
                "lsjson --stat of a file");
    EXPECT_TRUE(rclone_stat(exe, access, L"data", L"\\nothing", NULL, &fd, err, _countof(err)) == RCLONE_ERR_PATH_NOT_FOUND,
                "lsjson --stat of a missing path");
    EXPECT_TRUE(rclone_list_folder(exe, access, L"data", L"\\nothing", NULL, &items, &count, err, _countof(err)) ==
                    RCLONE_ERR_PATH_NOT_FOUND,
                "lsjson of a missing folder");
    EXPECT_TRUE(rclone_list_folder(exe, access, L"nosuch", L"", NULL, &items, &count, err, _countof(err)) ==
                    RCLONE_ERR_PATH_NOT_FOUND,
                "An unknown remote");
    EXPECT_TRUE(rclone_copy_file(exe, access, L"data", L"\\sub dir\\\u65e5\u672c b.txt", dest, FALSE, FALSE, &fd.ftLastWriteTime,
                                 0, NULL, NULL, err, _countof(err)) == RCLONE_OK &&
                    file_equals(dest, "live data"),
                "cat of a file");
    DeleteFileW(dest);

    /* Encrypted with `rclone config encryption set`, which takes the new password from the password command */
    WCHAR pw_cmd[MAX_PATH], command[MAX_PATH * 2];
    swprintf_s(pw_cmd, MAX_PATH, L"%ls\\pw.cmd", conf);
    EXPECT_TRUE(write_text_file(pw_cmd, "@echo pass \"x\"\r\n"), "Password command");
    swprintf_s(command, _countof(command), L"\"%ls\"", pw_cmd);
    RcloneCommandOutput out;
    RcloneResult res = rclone_exec_command(exe, ACCESS(conf_file, NULL, command), L"config encryption set", NULL, &out);
    rclone_free_command_output(&out);
    if (res != RCLONE_OK) {
        printf("[SKIP] test_live_rclone: this rclone cannot encrypt its configuration unattended\n");
    } else {
        EXPECT_TRUE(rclone_list_remotes(exe, ACCESS(conf_file, NULL, NULL), NULL, &items, &count, err, _countof(err)) ==
                        RCLONE_ERR_PASSWORD_NEEDED,
                    "Encrypted, no password: rclone needs one");
        EXPECT_TRUE(rclone_list_remotes(exe, ACCESS(conf_file, L"wrong", NULL), NULL, &items, &count, err, _countof(err)) ==
                        RCLONE_ERR_WRONG_PASSWORD,
                    "Encrypted, wrong password");
        EXPECT_TRUE(rclone_list_remotes(exe, ACCESS(conf_file, L"pass \"x\"", NULL), NULL, &items, &count, err,
                                        _countof(err)) == RCLONE_OK &&
                        count == 2,
                    "Encrypted, the right password");
        free(items);
        items = NULL; /* /analyze (C6001) does not know the next call writes it */
        EXPECT_TRUE(rclone_list_remotes(exe, ACCESS(conf_file, NULL, command), NULL, &items, &count, err, _countof(err)) ==
                            RCLONE_OK &&
                        count == 2,
                    "Encrypted, the password from the password command (path with spaces)");
        free(items);
        items = NULL; /* /analyze (C6001) does not know the next call writes it */
        EXPECT_TRUE(rclone_copy_file(exe, ACCESS(conf_file, L"wrong", NULL), L"data", L"\\sub dir\\\u65e5\u672c b.txt", dest,
                                     FALSE, FALSE, NULL, 0, NULL, NULL, err, _countof(err)) == RCLONE_ERR_WRONG_PASSWORD &&
                        GetFileAttributesW(dest) == INVALID_FILE_ATTRIBUTES,
                    "cat with a wrong password writes nothing");
    }

    DeleteFileW(pw_cmd);
    DeleteFileW(conf_file);
    DeleteFileW(file);
    RemoveDirectoryW(sub);
    RemoveDirectoryW(data);
    RemoveDirectoryW(conf);
    RemoveDirectoryW(root);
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
    printf("Running TCRcloneBrowser rclone CLI tests...\n");
    if (!locate_fake()) {
        printf("[FAIL] fake_rclone.exe is not next to the test\n");
        return 1;
    }
    test_quote_and_paths();
    test_describe_password();
    test_exec_arguments_and_environment();
    test_exec_results();
    test_exec_limits_and_failures();
    test_read_version();
    test_list_remotes();
    test_remote_type();
    test_storage_of();
    test_bucket_versioning();
    test_list_versions();
    test_details_size_about();
    test_list_folder();
    test_stat();
    test_copy_file();
    test_process_tree_ends();
    test_live_rclone();

#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
    if (!_CrtCheckMemory()) {
        printf("[FAIL] CRT heap integrity check failed.\n");
        g_tests_failed++;
    }
#endif
    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    }
    printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
    return 1;
}
