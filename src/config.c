#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "config.h"
#include "log.h"
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#define _CRTDBG_MAP_ALLOC
#include <stdlib.h>
#include <crtdbg.h>
#else
#include <stdlib.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>

/* Module-level directory state initialized at plugin load time */
static WCHAR g_plugin_dir[CONFIG_MAX_PATH] = {0};
static WCHAR g_tc_settings_dir[CONFIG_MAX_PATH] = {0}; /* Folder of wincmd.ini, from FsSetDefaultParams */

static BOOL is_space_char(WCHAR c) {
    return (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n');
}

/* Trims leading and trailing whitespace in-place */
static void trim_whitespace(WCHAR* str) {
    if (!str || str[0] == L'\0') return;

    WCHAR* start = str;
    while (*start && is_space_char(*start)) {
        start++;
    }

    size_t len = wcslen(start);
    while (len > 0 && is_space_char(start[len - 1])) {
        len--;
    }

    if (start != str && len > 0) {
        wmemmove(str, start, len);
    }
    str[len] = L'\0';
}

/* Removes surrounding double or single quotes in-place */
static void strip_quotes(WCHAR* str) {
    if (!str) return;
    size_t len = wcslen(str);
    if (len >= 2) {
        WCHAR first = str[0];
        WCHAR last  = str[len - 1];
        if ((first == L'"' && last == L'"') || (first == L'\'' && last == L'\'')) {
            wmemmove(str, str + 1, len - 2);
            str[len - 2] = L'\0';
        }
    }
}

/* Removes trailing path separators while preserving drive roots (e.g. "C:\") */
static void strip_trailing_separators(WCHAR* path) {
    if (!path) return;
    size_t len = wcslen(path);
    while (len > 1 && (path[len - 1] == L'\\' || path[len - 1] == L'/')) {
        if (len == 3 && path[1] == L':') {
            break; /* Keep "X:\" */
        }
        path[--len] = L'\0';
    }
}

/* Extracts the parent directory of a file path */
static void extract_parent_dir(const WCHAR* file_path, WCHAR* out_dir, size_t out_capacity) {
    if (!out_dir || out_capacity == 0) return;
    out_dir[0] = L'\0';
    if (!file_path || file_path[0] == L'\0') return;

    wcsncpy_s(out_dir, out_capacity, file_path, _TRUNCATE);

    WCHAR* last_sep = NULL;
    for (WCHAR* p = out_dir; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/') {
            last_sep = p;
        }
    }

    if (!last_sep) {
        out_dir[0] = L'\0';
        return;
    }

    if (last_sep == out_dir + 2 && out_dir[1] == L':') {
        last_sep[1] = L'\0'; /* Keep root "C:\" */
    } else {
        *last_sep = L'\0';
    }
}

/* Joins a directory and leaf name with a single backslash separator */
static BOOL join_path(const WCHAR* dir, const WCHAR* leaf, WCHAR* out_path, size_t out_capacity) {
    if (!out_path || out_capacity == 0 || !leaf) return FALSE;
    out_path[0] = L'\0';

    if (!dir || dir[0] == L'\0') {
        return wcsncpy_s(out_path, out_capacity, leaf, _TRUNCATE) == 0;
    }

    size_t dir_len = wcslen(dir);
    BOOL has_sep   = (dir[dir_len - 1] == L'\\' || dir[dir_len - 1] == L'/');
    /* Checked first: wcscat_s on a too-small buffer would terminate Total Commander */
    if (dir_len + (has_sep ? 0 : 1) + wcslen(leaf) >= out_capacity) return FALSE;

    wcscpy_s(out_path, out_capacity, dir);
    if (!has_sep) wcscat_s(out_path, out_capacity, L"\\");
    wcscat_s(out_path, out_capacity, leaf);
    return TRUE;
}

BOOL config_is_absolute_path(const WCHAR* p) {
    if (!p) return FALSE;
    if (((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' &&
        (p[2] == L'\\' || p[2] == L'/')) {
        return TRUE;
    }
    return (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/');
}

/* TRUE when `base` (the name up to its first dot, trailing spaces ignored) is a DOS device name */
static BOOL is_dos_device_name(const WCHAR* base, size_t len) {
    static const WCHAR* const devices[] = {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"};
    while (len > 0 && base[len - 1] == L' ') len--;
    for (size_t i = 0; i < _countof(devices); ++i) {
        if (len == wcslen(devices[i]) && _wcsnicmp(base, devices[i], len) == 0) return TRUE;
    }
    /* COM0-COM9, LPT0-LPT9 and the superscript digits 1-3 that Windows treats the same way */
    if (len == 4 && (_wcsnicmp(base, L"COM", 3) == 0 || _wcsnicmp(base, L"LPT", 3) == 0)) {
        WCHAR d = base[3];
        return (d >= L'0' && d <= L'9') || d == L'\u00B9' || d == L'\u00B2' || d == L'\u00B3';
    }
    return FALSE;
}

/* Bidi embeddings, overrides and isolates: "x\u202Etxt.exe" shows as "xexe.txt" */
static BOOL is_bidi_control(WCHAR c) {
    return (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

/* config_is_plain_file_name() for the component of `len` characters at `name` */
static BOOL plain_component(const WCHAR* name, size_t len) {
    if (len == 0 || name[len - 1] == L'.' || name[len - 1] == L' ') return FALSE;
    for (size_t i = 0; i < len; ++i) {
        if (name[i] < 0x20 || wcschr(L"<>:\"|?*", name[i]) != NULL || is_bidi_control(name[i])) return FALSE;
    }
    size_t base = 0;
    while (base < len && name[base] != L'.') base++;
    return !is_dos_device_name(name, base);
}

BOOL config_is_plain_file_name(const WCHAR* path) {
    if (!path) return FALSE;
    const WCHAR* name = path;
    for (const WCHAR* p = path; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/') name = p + 1;
    }
    return plain_component(name, wcslen(name));
}

static BOOL is_ascii_letter(WCHAR c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

/* Length of the root of the absolute `path` ("X:\", "\\server\share\", "\\?\X:\", "\\?\UNC\s\h\"), 0 if none */
static size_t local_root_length(const WCHAR* path) {
    size_t i = 0;
    if (wcsncmp(path, L"\\\\?\\", 4) == 0) {
        i = 4;
        if (_wcsnicmp(path + 4, L"UNC\\", 4) != 0) {
            return (is_ascii_letter(path[4]) && path[5] == L':' && path[6] == L'\\') ? 7 : 0;
        }
        i = 8;
    } else if (is_ascii_letter(path[0]) && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        return 3;
    } else if ((path[0] == L'\\' || path[0] == L'/') && (path[1] == L'\\' || path[1] == L'/')) {
        i = 2;
    } else {
        return 0;
    }
    for (int part = 0; part < 2; ++part) { /* server, share */
        size_t start = i;
        while (path[i] != L'\0' && path[i] != L'\\' && path[i] != L'/') i++;
        if (i == start || path[i] == L'\0') return 0;
        i++;
    }
    return i;
}

BOOL config_is_plain_local_path(const WCHAR* path) {
    if (!path) return FALSE;
    size_t root = local_root_length(path);
    if (root == 0) return FALSE;
    const WCHAR* p = path + root;
    if (*p == L'\0') return FALSE;
    while (*p != L'\0') {
        const WCHAR* start = p;
        while (*p != L'\0' && *p != L'\\' && *p != L'/') p++;
        if (!plain_component(start, (size_t)(p - start))) return FALSE; /* Also an empty one, or none last */
        if (*p != L'\0') {
            p++;
            if (*p == L'\0') return FALSE; /* A trailing separator: no file name */
        }
    }
    return TRUE;
}

/* Checks whether path points to an existing regular file */
static BOOL file_exists(const WCHAR* path) {
    if (!path || path[0] == L'\0') return FALSE;
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

/* Checks whether a string contains directory separators or a drive colon */
static BOOL has_path_component(const WCHAR* path) {
    if (!path) return FALSE;
    for (const WCHAR* p = path; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/' || *p == L':') return TRUE;
    }
    return FALSE;
}

/* Checks whether a path is relative (not rooted with "\" or "X:") */
static BOOL is_relative_path(const WCHAR* path) {
    if (!path || path[0] == L'\0') return TRUE;
    if (path[0] == L'\\' || path[0] == L'/') return FALSE;
    if (wcslen(path) >= 2 && path[1] == L':') return FALSE;
    return TRUE;
}

/* Validates that an alias is a legal single-level Windows directory name */
static BOOL is_valid_alias(const WCHAR* alias) {
    if (!alias || alias[0] == L'\0') return FALSE;
    if (wcscmp(alias, L".") == 0 || wcscmp(alias, L"..") == 0) return FALSE;

    const WCHAR* invalid_chars = L"\\/:*?\"<>|";
    for (const WCHAR* p = alias; *p != L'\0'; ++p) {
        if (*p < 32 || wcschr(invalid_chars, *p) != NULL) {
            return FALSE;
        }
    }
    return TRUE;
}

void config_set_plugin_dir(const WCHAR* dir_path) {
    if (!dir_path) {
        g_plugin_dir[0] = L'\0';
        return;
    }
    wcsncpy_s(g_plugin_dir, CONFIG_MAX_PATH, dir_path, _TRUNCATE);
    trim_whitespace(g_plugin_dir);
    strip_quotes(g_plugin_dir);
    strip_trailing_separators(g_plugin_dir);
}

void config_set_plugin_dir_from_module(HMODULE hModule) {
    WCHAR module_path[CONFIG_MAX_PATH] = {0};
    DWORD len = GetModuleFileNameW(hModule, module_path, CONFIG_MAX_PATH);
    if (len == 0 || len >= CONFIG_MAX_PATH) {
        return;
    }
    WCHAR parent_dir[CONFIG_MAX_PATH] = {0};
    extract_parent_dir(module_path, parent_dir, CONFIG_MAX_PATH);
    config_set_plugin_dir(parent_dir);
}

const WCHAR* config_get_plugin_dir(void) {
    return g_plugin_dir;
}

void config_set_tc_default_ini(const char* default_ini_name) {
    g_tc_settings_dir[0] = L'\0';
    if (!default_ini_name) return;
    WCHAR path[CONFIG_MAX_PATH] = {0};
    int len = MultiByteToWideChar(CP_ACP, 0, default_ini_name, (int)strnlen(default_ini_name, MAX_PATH), path,
                                  CONFIG_MAX_PATH - 1);
    if (len <= 0 || !config_is_absolute_path(path)) return; /* Never relative to the current directory */
    extract_parent_dir(path, g_tc_settings_dir, CONFIG_MAX_PATH);
    strip_trailing_separators(g_tc_settings_dir);
}

BOOL config_get_user_ini_path(WCHAR* out_path, size_t out_capacity) {
    if (!out_path || out_capacity == 0) return FALSE;
    out_path[0] = L'\0';

    WCHAR appdata[CONFIG_MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"APPDATA", appdata, CONFIG_MAX_PATH);
    if (n == 0 || n >= CONFIG_MAX_PATH) return FALSE;
    trim_whitespace(appdata);
    strip_trailing_separators(appdata);
    if (!config_is_absolute_path(appdata)) return FALSE; /* Never relative to the current directory */

    WCHAR ghisler_dir[CONFIG_MAX_PATH] = {0};
    if (!join_path(appdata, CONFIG_USER_SUBDIR, ghisler_dir, CONFIG_MAX_PATH) ||
        !join_path(ghisler_dir, CONFIG_INI_FILENAME, out_path, out_capacity)) {
        out_path[0] = L'\0';
        return FALSE;
    }
    return TRUE;
}

BOOL config_resolve_ini_path(WCHAR* out_path, size_t out_capacity) {
    if (!out_path || out_capacity == 0) return FALSE;
    out_path[0] = L'\0';

    /* 1. Total Commander's own settings folder: <folder of wincmd.ini>\TCRcloneBrowser.ini */
    WCHAR tc_candidate[CONFIG_MAX_PATH] = {0};
    if (g_tc_settings_dir[0] != L'\0' && join_path(g_tc_settings_dir, CONFIG_INI_FILENAME, tc_candidate, CONFIG_MAX_PATH) &&
        file_exists(tc_candidate)) {
        wcsncpy_s(out_path, out_capacity, tc_candidate, _TRUNCATE);
        return TRUE;
    }

    /* 2. Per-user override: %APPDATA%\GHISLER\TCRcloneBrowser.ini */
    WCHAR user_candidate[CONFIG_MAX_PATH] = {0};
    if (config_get_user_ini_path(user_candidate, CONFIG_MAX_PATH) && file_exists(user_candidate)) {
        wcsncpy_s(out_path, out_capacity, user_candidate, _TRUNCATE);
        return TRUE;
    }

    /* 3. System-wide file: <plugin_dir>\TCRcloneBrowser.ini */
    if (g_plugin_dir[0] != L'\0') {
        join_path(g_plugin_dir, CONFIG_INI_FILENAME, out_path, out_capacity);
        return file_exists(out_path);
    }
    return FALSE;
}

/*
 * Reads a whole INI file into a heap-allocated, NUL-terminated wide string (caller frees).
 * Encoding: a UTF-16 LE/BE or UTF-8 byte-order mark is honoured; without one the file is UTF-8,
 * the default of today's editors. The Win32 GetPrivateProfile* APIs are not used because they
 * read a BOM-less file in the ANSI code page and garble non-ASCII paths saved as UTF-8. A
 * BOM-less file that is not valid UTF-8 is decoded in the ANSI code page instead (what older
 * editors call "ANSI").
 * Returns NULL when the file cannot be read, exceeds CONFIG_MAX_INI_BYTES or holds a NUL
 * character (the text after it would be dropped without a word).
 */
static WCHAR* read_ini_text(const WCHAR* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size = {0};
    unsigned char* bytes = NULL;
    DWORD got = 0;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart <= CONFIG_MAX_INI_BYTES) {
        bytes = (unsigned char*)malloc((size_t)size.QuadPart + 1);
        if (bytes && !ReadFile(h, bytes, (DWORD)size.QuadPart, &got, NULL)) {
            free(bytes);
            bytes = NULL;
        }
    }
    CloseHandle(h);
    if (!bytes) return NULL;

    WCHAR* text = NULL;
    size_t decoded = 0;
    if (got >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF))) {
        BOOL big_endian = (bytes[0] == 0xFE);
        size_t count = (got - 2) / 2;
        text = (WCHAR*)malloc((count + 1) * sizeof(WCHAR));
        if (text) {
            for (size_t i = 0; i < count; ++i) {
                unsigned char b0 = bytes[2 + 2 * i], b1 = bytes[3 + 2 * i];
                text[i] = (WCHAR)(big_endian ? ((b0 << 8) | b1) : ((b1 << 8) | b0));
            }
            text[count] = L'\0';
            decoded     = count;
        }
    } else {
        BOOL has_bom = (got >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF);
        const char* src = (const char*)bytes + (has_bom ? 3 : 0);
        int len = (int)got - (has_bom ? 3 : 0);
        UINT code_page = CP_UTF8;
        int wlen = (len > 0) ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, len, NULL, 0) : 0;
        if (len > 0 && wlen == 0) {
            code_page = has_bom ? CP_UTF8 : CP_ACP;
            wlen = MultiByteToWideChar(code_page, 0, src, len, NULL, 0);
        }
        text = (WCHAR*)malloc(((size_t)wlen + 1) * sizeof(WCHAR));
        if (text) {
            if (wlen > 0 && MultiByteToWideChar(code_page, 0, src, len, text, wlen) != wlen) {
                wlen = 0;
            }
            text[wlen] = L'\0';
            decoded    = (size_t)wlen;
        }
    }
    free(bytes);
    if (text && wcslen(text) != decoded) {
        free(text);
        return NULL;
    }
    return text;
}

/*
 * Walks "key=value" lines of INI text in place (the text is modified). Lines starting with ';'
 * or '#' and lines without '=' are skipped; "[name]" lines change the current section. Key and
 * value are trimmed, the value is also unquoted (`unquoted` tells which quote was removed). Section
 * names compare case-insensitively. A section name ends at the first ']', except that of a
 * [Config: <alias>] section, which ends at the last one when only whitespace follows it: an
 * alias may contain ']'.
 */
typedef struct {
    WCHAR*       cursor;
    const WCHAR* section;
    WCHAR        unquoted; /* The quote character removed around the last value, or 0 */
} IniReader;

static BOOL starts_with_icase(const WCHAR* text, const WCHAR* prefix) {
    return _wcsnicmp(text, prefix, wcslen(prefix)) == 0;
}

static BOOL ini_next_entry(IniReader* r, WCHAR** key, WCHAR** value) {
    while (r->cursor && *r->cursor != L'\0') {
        WCHAR* line = r->cursor;
        WCHAR* eol = line + wcscspn(line, L"\r\n");
        r->cursor = (*eol != L'\0') ? eol + 1 : eol;
        *eol = L'\0';

        while (is_space_char(*line)) line++;
        if (*line == L'\0' || *line == L';' || *line == L'#') continue;

        if (*line == L'[') {
            WCHAR* close = wcschr(line, L']');
            WCHAR* name  = line + 1;
            while (is_space_char(*name)) name++;
            if (close && starts_with_icase(name, CONFIG_SECTION_PREFIX)) {
                WCHAR* last = wcsrchr(line, L']'); /* Not NULL: the line has a ']' (close) */
                const WCHAR* after = last ? last + 1 : L"x";
                while (is_space_char(*after)) after++;
                if (*after == L'\0') close = last;
            }
            if (close) {
                *close = L'\0';
                trim_whitespace(line + 1);
                r->section = line + 1;
            }
            continue;
        }

        WCHAR* eq = wcschr(line, L'=');
        if (!eq) continue;
        *eq = L'\0';
        trim_whitespace(line);
        WCHAR* val = eq + 1;
        trim_whitespace(val);
        size_t val_len = wcslen(val);
        r->unquoted = (val_len >= 2 && (val[0] == L'"' || val[0] == L'\'') && val[val_len - 1] == val[0]) ? val[0] : 0;
        strip_quotes(val);
        trim_whitespace(val);
        *key   = line;
        *value = val;
        return TRUE;
    }
    return FALSE;
}

static BOOL ini_in_section(const IniReader* r, const WCHAR* section) {
    return r->section && _wcsicmp(r->section, section) == 0;
}

/*
 * Looks for an executable only inside the directories listed in %PATH%. Unlike SearchPathW, the
 * current directory (which follows the Total Commander panel) is never searched, so a planted
 * "rclone.exe" in a browsed folder cannot hijack the lookup. Entries that are not absolute (".",
 * "bin", "C:tools", an unexpanded "%SystemRoot%\system32") would resolve against the current
 * directory and are skipped. Result is an absolute path.
 */
static BOOL find_in_path_env(const WCHAR* name, WCHAR* out_path, size_t out_capacity) {
    WCHAR file_name[MAX_PATH];
    BOOL add_ext = wcschr(name, L'.') == NULL;
    if (wcslen(name) + (add_ext ? 4 : 0) >= _countof(file_name)) return FALSE;
    wcscpy_s(file_name, _countof(file_name), name);
    if (add_ext) wcscat_s(file_name, _countof(file_name), L".exe");

    DWORD need = GetEnvironmentVariableW(L"PATH", NULL, 0);
    WCHAR* path_env = (need > 0) ? (WCHAR*)malloc(need * sizeof(WCHAR)) : NULL;
    if (!path_env) return FALSE;
    if (GetEnvironmentVariableW(L"PATH", path_env, need) >= need) {
        free(path_env);
        return FALSE;
    }

    BOOL found = FALSE;
    WCHAR* ctx = NULL;
    for (WCHAR* dir = wcstok_s(path_env, L";", &ctx); dir && !found; dir = wcstok_s(NULL, L";", &ctx)) {
        WCHAR candidate[CONFIG_MAX_PATH];
        trim_whitespace(dir);
        strip_quotes(dir);
        if (config_is_absolute_path(dir) && join_path(dir, file_name, candidate, CONFIG_MAX_PATH) &&
            file_exists(candidate)) {
            DWORD len = GetFullPathNameW(candidate, (DWORD)out_capacity, out_path, NULL);
            found = (len > 0 && len < out_capacity);
        }
    }
    free(path_env);
    return found;
}

/* Fills `error` (if given) with a printf-style message; always NUL-terminated */
static void set_error(WCHAR* error, size_t error_capacity, const WCHAR* fmt, ...) {
    if (!error || error_capacity == 0) return;
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(error, error_capacity, _TRUNCATE, fmt, args);
    va_end(args);
}

/* Looks for `name` (".exe" appended when it has no extension) in the plugin folder, then in PATH */
static BOOL find_in_plugin_dir_or_path(const WCHAR* name, WCHAR* out_path, size_t out_capacity) {
    WCHAR file_name[MAX_PATH];
    BOOL add_ext = wcschr(name, L'.') == NULL;
    if (wcslen(name) + (add_ext ? 4 : 0) >= _countof(file_name)) return FALSE;
    wcscpy_s(file_name, _countof(file_name), name);
    if (add_ext) wcscat_s(file_name, _countof(file_name), L".exe");

    WCHAR candidate[CONFIG_MAX_PATH];
    if (g_plugin_dir[0] != L'\0' && join_path(g_plugin_dir, file_name, candidate, CONFIG_MAX_PATH) &&
        file_exists(candidate)) {
        wcsncpy_s(out_path, out_capacity, candidate, _TRUNCATE);
        return TRUE;
    }
    return find_in_path_env(file_name, out_path, out_capacity);
}

/*
 * Expands %VARIABLES% in a path setting. FALSE when the result does not fit or a variable is not
 * set (ExpandEnvironmentStringsW leaves it as written, which no file is named like): `out` then
 * holds the value as written.
 */
static BOOL expand_setting(const WCHAR* value, WCHAR* out, size_t cap) {
    wcsncpy_s(out, cap, value, _TRUNCATE);
    if (!wcschr(value, L'%')) return wcslen(value) < cap;
    WCHAR expanded[CONFIG_MAX_PATH];
    DWORD n = ExpandEnvironmentStringsW(value, expanded, CONFIG_MAX_PATH);
    if (n == 0 || n > CONFIG_MAX_PATH || n > cap) return FALSE;
    /* An unset variable stays "%NAME%": a path with two '%' left is refused rather than guessed at */
    const WCHAR* first = wcschr(expanded, L'%');
    if (first && wcschr(first + 1, L'%')) return FALSE;
    wcscpy_s(out, cap, expanded);
    return TRUE;
}

/*
 * A file named by a setting whose environment variables are already expanded (`expanded`; `value`
 * as written, for the message): a full path or one relative to the plugin folder, and it must
 * exist. FALSE with `error` (CONFIG_ERROR_CHARS) set otherwise:
 * "<what>=<value> (set in <where> of <ini>) <reason>".
 */
static BOOL resolve_expanded_file(const WCHAR* what, const WCHAR* where, const WCHAR* value, const WCHAR* expanded,
                                  const WCHAR* ini_path, WCHAR* out, size_t cap, WCHAR* error) {
    WCHAR candidate[CONFIG_MAX_PATH] = {0};
    const WCHAR* reason = NULL;
    if (config_is_absolute_path(expanded)) {
        wcscpy_s(candidate, CONFIG_MAX_PATH, expanded);
    } else if (!is_relative_path(expanded)) {
        reason = L"depends on the current drive or folder. Use a full path or a path relative to the plugin folder.";
    } else if (g_plugin_dir[0] == L'\0' || !join_path(g_plugin_dir, expanded, candidate, CONFIG_MAX_PATH)) {
        reason = L"cannot be resolved against the plugin folder.";
    }
    if (!reason && !file_exists(candidate)) {
        _snwprintf_s(error, CONFIG_ERROR_CHARS, _TRUNCATE, L"%ls=%ls (set in %ls of %ls) does not exist or is not a file: %ls",
                     what, value, where, ini_path, candidate);
        return FALSE;
    }
    if (!reason && wcslen(candidate) >= cap) reason = L"is too long.";
    if (reason) {
        _snwprintf_s(error, CONFIG_ERROR_CHARS, _TRUNCATE, L"%ls=%ls (set in %ls of %ls) %ls", what, value, where,
                     ini_path, reason);
        return FALSE;
    }
    wcscpy_s(out, cap, candidate);
    return TRUE;
}

/* resolve_expanded_file() of a setting as written: its environment variables expanded first */
static BOOL resolve_setting_file(const WCHAR* what, const WCHAR* where, const WCHAR* value, const WCHAR* ini_path,
                                 WCHAR* out, size_t cap, WCHAR* error) {
    WCHAR expanded[CONFIG_MAX_PATH];
    if (wcslen(value) >= CONFIG_MAX_PATH || !expand_setting(value, expanded, CONFIG_MAX_PATH)) {
        _snwprintf_s(error, CONFIG_ERROR_CHARS, _TRUNCATE, L"%ls=%ls (set in %ls of %ls) %ls", what, value, where,
                     ini_path,
                     wcschr(value, L'%') ? L"names an environment variable that is not set, or is too long."
                                         : L"is too long.");
        return FALSE;
    }
    return resolve_expanded_file(what, where, value, expanded, ini_path, out, cap, error);
}

BOOL config_resolve_rclone_path(
    const WCHAR* ini_path,
    WCHAR* out_path,
    size_t out_capacity,
    WCHAR* error,
    size_t error_capacity
) {
    if (error && error_capacity > 0) error[0] = L'\0';
    if (!out_path || out_capacity == 0) return FALSE;
    out_path[0] = L'\0';

    /* Read [Settings] RclonePath (first occurrence) if an existing INI file is provided */
    WCHAR configured_val[CONFIG_MAX_PATH] = {0};
    BOOL configured = FALSE, too_long = FALSE;
    WCHAR* ini_text = (ini_path && file_exists(ini_path)) ? read_ini_text(ini_path) : NULL;
    if (ini_text) {
        IniReader reader = {ini_text, NULL, 0};
        WCHAR *key = NULL, *value = NULL;
        while (ini_next_entry(&reader, &key, &value)) {
            if (ini_in_section(&reader, L"Settings") && _wcsicmp(key, L"RclonePath") == 0) {
                /* An over-long value is refused rather than truncated into a different path */
                configured = value[0] != L'\0';
                too_long   = wcslen(value) >= CONFIG_MAX_PATH;
                if (!too_long) wcsncpy_s(configured_val, CONFIG_MAX_PATH, value, _TRUNCATE);
                break;
            }
        }
        free(ini_text);
    }

    /* Not found: the bare name stays in out_path (rclone_exec_command refuses it, never searching
       the cwd) and `error` says why */
    wcsncpy_s(out_path, out_capacity, CONFIG_DEFAULT_RCLONE_EXE, _TRUNCATE);

    /* 1. An explicit [Settings] RclonePath is used as written or not at all: falling back to
          another rclone.exe would hide that the configured one is missing */
    if (configured) {
        WCHAR candidate[CONFIG_MAX_PATH] = {0};
        if (too_long) {
            set_error(error, error_capacity, L"RclonePath in %ls is too long.", ini_path);
            return FALSE;
        }
        if (!has_path_component(configured_val) && !wcschr(configured_val, L'%')) {
            /* Bare name such as "rclone-custom.exe" or "rclone-custom": plugin folder, then PATH */
            if (find_in_plugin_dir_or_path(configured_val, candidate, CONFIG_MAX_PATH)) {
                wcsncpy_s(out_path, out_capacity, candidate, _TRUNCATE);
                return TRUE;
            }
            set_error(error, error_capacity,
                      L"RclonePath=%ls (set in %ls) was found neither in the plugin folder nor in PATH.",
                      configured_val, ini_path);
            return FALSE;
        }
        WCHAR message[CONFIG_ERROR_CHARS];
        if (!resolve_setting_file(L"RclonePath", L"[Settings]", configured_val, ini_path, candidate, CONFIG_MAX_PATH,
                                  message)) {
            set_error(error, error_capacity, L"%ls", message);
            return FALSE;
        }
        wcsncpy_s(out_path, out_capacity, candidate, _TRUNCATE);
        return TRUE;
    }

    /* 2. <plugin_dir>\rclone.exe, 3. the directories listed in PATH */
    WCHAR found[CONFIG_MAX_PATH] = {0};
    if (find_in_plugin_dir_or_path(CONFIG_DEFAULT_RCLONE_EXE, found, CONFIG_MAX_PATH)) {
        wcsncpy_s(out_path, out_capacity, found, _TRUNCATE);
        return TRUE;
    }
    set_error(error, error_capacity,
              L"rclone.exe not found. Set RclonePath in " CONFIG_INI_FILENAME L" or place rclone.exe in the "
              L"plugin folder or in a folder listed in PATH.");
    return FALSE;
}

/* Parses a plain decimal number (digits only, at most 4294967295) */
static BOOL parse_decimal(const WCHAR* text, DWORD* out) {
    if (!text || text[0] == L'\0') return FALSE;
    unsigned long long value = 0;
    for (const WCHAR* p = text; *p; ++p) {
        if (*p < L'0' || *p > L'9') return FALSE;
        value = value * 10 + (unsigned long long)(*p - L'0');
        if (value > 0xFFFFFFFFull) return FALSE;
    }
    *out = (DWORD)value;
    return TRUE;
}

/* TRUE for yes/true/on/1 (case-insensitive); FALSE for no/false/off/0 and anything else */
static BOOL parse_yes(const WCHAR* text) {
    return text && (_wcsicmp(text, L"yes") == 0 || _wcsicmp(text, L"true") == 0 || _wcsicmp(text, L"on") == 0 ||
                    wcscmp(text, L"1") == 0);
}

/* TRUE for no/false/off/0 (case-insensitive) */
static BOOL parse_no(const WCHAR* text) {
    return text && (_wcsicmp(text, L"no") == 0 || _wcsicmp(text, L"false") == 0 || _wcsicmp(text, L"off") == 0 ||
                    wcscmp(text, L"0") == 0);
}

/* ------------------------------------------------------------------------------------------ */
/* [Config: <alias>] sections                                                                 */
/* ------------------------------------------------------------------------------------------ */

/* The settings of one [Config: <alias>] section until they are applied to the configuration */
typedef struct {
    WCHAR alias[MAX_PATH];
    WCHAR password_command[CONFIG_MAX_PATH];
    WCHAR server_modtime[CONFIG_MAX_PATH];
    WCHAR no_modtime[CONFIG_MAX_PATH];
    DWORD connect_timeout_s;
    int low_level_retries;
    BOOL drive_skip_gdocs, drive_skip_shortcuts, drive_shared_with_me, drive_trashed_only;
    WCHAR drive_export_formats[64];
    BOOL version_at_auto;
    WCHAR version_at[CONFIG_MAX_PATH];
    WCHAR error[CONFIG_ERROR_CHARS]; /* The first unusable setting */
    BOOL command_seen;                /* The first occurrence of each key wins */
    BOOL modtime_seen, no_modtime_seen, timeout_seen, retries_seen;
    BOOL gdocs_seen, shortcuts_seen, shared_seen, trashed_seen, formats_seen, version_at_seen;
} SectionSettings;

/* Sets the section's error, unless an earlier setting already did */
static void section_error(SectionSettings* s, const WCHAR* key, const WCHAR* value, const WCHAR* ini_path,
                          const WCHAR* fmt, ...) {
    if (s->error[0] != L'\0') return;
    int n = _snwprintf_s(s->error, CONFIG_ERROR_CHARS, _TRUNCATE, L"%ls=%ls (set in [Config: %ls] of %ls) ", key,
                         value, s->alias, ini_path);
    if (n < 0) return;
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(s->error + n, CONFIG_ERROR_CHARS - (size_t)n, _TRUNCATE, fmt, args);
    va_end(args);
}

/*
 * Splits `cmd` the way rclone reads --password-command (a SpaceSepList: one CSV record with ' ' as
 * the separator, Go's encoding/csv): a field is either plain text without '"' or starts and ends
 * with '"', a '"' inside it written as '""'; backslashes are ordinary characters. Copies the first
 * field into `first` (cut to `cap`, '""' kept as written) and returns the number of fields, or -1
 * when rclone would refuse the text (a stray or unclosed quote) or it has an empty field (two
 * spaces in a row, or a space at either end).
 */
static int split_rclone_command(const WCHAR* cmd, WCHAR* first, size_t cap) {
    int count = 0;
    first[0]  = L'\0';
    const WCHAR* p = cmd;
    for (;;) {
        const WCHAR* start = p;
        if (*p == L'"') {
            for (++p;; ++p) {
                if (*p == L'\0') return -1;
                if (*p == L'"') {
                    if (p[1] == L'"') {
                        ++p;
                        continue;
                    }
                    break;
                }
            }
            ++p; /* The closing quote */
            if (*p != L' ' && *p != L'\0') return -1;
        } else {
            while (*p != L' ' && *p != L'\0') {
                if (*p == L'"') return -1;
                ++p;
            }
        }
        size_t len = (size_t)(p - start);
        if (len == 0) return -1;
        if (count == 0) {
            const WCHAR* text = start;
            if (*start == L'"') text++, len -= 2;
            if (len >= cap) len = cap - 1;
            wmemcpy(first, text, len);
            first[len] = L'\0';
        }
        count++;
        if (*p == L'\0') return count;
        ++p; /* The separating space */
    }
}

/*
 * PasswordCommand as rclone gets it, into `out` (CONFIG_MAX_PATH). Quotes around the whole value
 * are the INI file's, as for every other key, unless the value still holds that quote inside, when
 * they belonged to its first and last field ("C:\a b\pw.exe" "x y") and are put back. Environment
 * variables are expanded once, after that: PasswordCommand=%RCLONE_PASSWORD_COMMAND% takes over the
 * command set for rclone outside Total Commander (the plugin never passes RCLONE_* variables on by
 * itself). A command without '"' that names an existing file (resolved like RclonePath) is that
 * program, passed in double quotes so rclone does not split it at its spaces. Anything else is a
 * command line as rclone splits it (split_rclone_command) whose program is a full path that exists
 * or a bare name. FALSE with the section's error set.
 */
static BOOL resolve_password_command(SectionSettings* s, const WCHAR* value, WCHAR unquoted, const WCHAR* ini_path,
                                     WCHAR* out) {
    static const WCHAR key[] = L"PasswordCommand";
    WCHAR written[CONFIG_MAX_PATH], command[CONFIG_MAX_PATH];
    if (wcslen(value) + 2 >= CONFIG_MAX_PATH) {
        section_error(s, key, value, ini_path, L"is too long.");
        return FALSE;
    }
    if (unquoted != 0 && wcschr(value, unquoted)) {
        _snwprintf_s(written, CONFIG_MAX_PATH, _TRUNCATE, L"%lc%ls%lc", unquoted, value, unquoted);
    } else {
        wcscpy_s(written, CONFIG_MAX_PATH, value);
    }
    if (!expand_setting(written, command, CONFIG_MAX_PATH)) {
        section_error(s, key, value, ini_path, L"names an environment variable that is not set, or is too long.");
        return FALSE;
    }
    for (const WCHAR* p = command; *p; ++p) {
        if (*p < 0x20 || *p == 0x7F) {
            section_error(s, key, value, ini_path, L"contains a control character.");
            return FALSE;
        }
    }

    if (!wcschr(command, L'"')) {
        /* A plain path, as RclonePath: a bare name in the plugin folder, then in PATH */
        WCHAR program[CONFIG_MAX_PATH] = {0};
        WCHAR ignored[CONFIG_ERROR_CHARS];
        BOOL found = has_path_component(command)
                         ? resolve_expanded_file(key, L"", value, command, ini_path, program, CONFIG_MAX_PATH, ignored)
                         : find_in_plugin_dir_or_path(command, program, CONFIG_MAX_PATH);
        if (found) {
            if (wcslen(program) + 2 >= CONFIG_MAX_PATH) {
                section_error(s, key, value, ini_path, L"is too long.");
                return FALSE;
            }
            _snwprintf_s(out, CONFIG_MAX_PATH, _TRUNCATE, L"\"%ls\"", program);
            return TRUE;
        }
        if (!wcschr(command, L' ')) {
            section_error(s, key, value, ini_path,
                          has_path_component(command) ? L"does not exist or is not a file."
                                                      : L"was found neither in the plugin folder nor in PATH.");
            return FALSE;
        }
    }

    WCHAR program[CONFIG_MAX_PATH];
    if (split_rclone_command(command, program, CONFIG_MAX_PATH) < 0) {
        section_error(s, key, command, ini_path,
                      L"is not a command line rclone can split: put a path with spaces in double quotes, "
                      L"separate arguments with single spaces and write a quote inside quotes as \"\". "
                      L"Example: \"C:\\My Tools\\get-password.exe\" --name rclone");
        return FALSE;
    }
    if (wcsstr(program, L"\"\"")) {
        section_error(s, key, command, ini_path, L"starts with a program whose name has a quote.");
        return FALSE;
    }
    if (has_path_component(program) && !config_is_absolute_path(program)) {
        section_error(s, key, command, ini_path,
                      L"starts with a program that depends on the current drive or folder. Use its full path, "
                      L"or a bare name found in PATH.");
        return FALSE;
    }
    if (config_is_absolute_path(program) && !file_exists(program)) {
        section_error(s, key, command, ini_path, L"starts with a program that does not exist: %ls", program);
        return FALSE;
    }
    wcscpy_s(out, CONFIG_MAX_PATH, command);
    return TRUE;
}

/*
 * ServerModTime or NoModTime (`key`) into `out` (CONFIG_MAX_PATH): yes is "*", no or empty is none,
 * anything else the patterns separated by ',' with the spaces around them dropped and empty ones
 * left out
 */
static void resolve_remote_patterns(SectionSettings* s, const WCHAR* key, const WCHAR* value, const WCHAR* ini_path,
                                    WCHAR* out) {
    out[0] = L'\0';
    if (parse_yes(value)) {
        wcscpy_s(out, CONFIG_MAX_PATH, L"*");
        return;
    }
    if (parse_no(value)) return;
    size_t used = 0;
    for (const WCHAR* p = value; *p;) {
        while (*p == L' ' || *p == L'\t' || *p == L',') ++p;
        const WCHAR* start = p;
        while (*p && *p != L',') ++p;
        const WCHAR* end = p;
        while (end > start && (end[-1] == L' ' || end[-1] == L'\t')) --end;
        size_t len = (size_t)(end - start);
        if (len == 0) continue;
        if (used + len + 2 > CONFIG_MAX_PATH) {
            out[0] = L'\0';
            section_error(s, key, value, ini_path, L"is too long.");
            return;
        }
        if (used > 0) out[used++] = L',';
        wmemcpy(out + used, start, len);
        used += len;
        out[used] = L'\0';
    }
}

/* DriveExportFormats into the section: spaces dropped, then letters, digits and ',' only */
static void resolve_export_formats(SectionSettings* s, const WCHAR* value, const WCHAR* ini_path) {
    WCHAR* out  = s->drive_export_formats;
    size_t used = 0;
    out[0]      = L'\0';
    for (const WCHAR* p = value; *p; ++p) {
        if (*p == L' ' || *p == L'\t') continue;
        BOOL ok = (*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9') || *p == L',';
        if (!ok || used + 1 >= _countof(s->drive_export_formats)) {
            out[0] = L'\0';
            section_error(s, L"DriveExportFormats", value, ini_path,
                          ok ? L"is too long." : L"may hold only format names (letters and digits) separated by ','.");
            return;
        }
        out[used++] = *p;
        out[used]   = L'\0';
    }
}

/* Reads one key=value line of a [Config: <alias>] section; unknown keys are ignored */
static void read_section_setting(SectionSettings* s, const WCHAR* key, const WCHAR* value, WCHAR unquoted,
                                 const WCHAR* ini_path) {
    DWORD number = 0;
    if (_wcsicmp(key, L"ServerModTime") == 0) {
        if (!s->modtime_seen) resolve_remote_patterns(s, key, value, ini_path, s->server_modtime);
        s->modtime_seen = TRUE;
    } else if (_wcsicmp(key, L"NoModTime") == 0) {
        if (!s->no_modtime_seen) resolve_remote_patterns(s, key, value, ini_path, s->no_modtime);
        s->no_modtime_seen = TRUE;
    } else if (_wcsicmp(key, L"ConnectTimeoutSeconds") == 0) {
        if (!s->timeout_seen && value[0] != L'\0') {
            if (parse_decimal(value, &number) && number >= 1 && number <= 86400) {
                s->connect_timeout_s = number;
            } else {
                section_error(s, key, value, ini_path, L"is not a number of seconds from 1 to 86400.");
            }
        }
        s->timeout_seen = TRUE;
    } else if (_wcsicmp(key, L"LowLevelRetries") == 0) {
        if (!s->retries_seen && value[0] != L'\0') {
            if (parse_decimal(value, &number) && number <= 100) {
                s->low_level_retries = (int)number;
            } else {
                section_error(s, key, value, ini_path, L"is not a number from 0 to 100.");
            }
        }
        s->retries_seen = TRUE;
    } else if (_wcsicmp(key, L"DriveSkipGdocs") == 0) {
        if (!s->gdocs_seen) s->drive_skip_gdocs = parse_yes(value);
        s->gdocs_seen = TRUE;
    } else if (_wcsicmp(key, L"DriveSkipShortcuts") == 0) {
        if (!s->shortcuts_seen) s->drive_skip_shortcuts = parse_yes(value);
        s->shortcuts_seen = TRUE;
    } else if (_wcsicmp(key, L"DriveSharedWithMe") == 0) {
        if (!s->shared_seen) s->drive_shared_with_me = parse_yes(value);
        s->shared_seen = TRUE;
    } else if (_wcsicmp(key, L"DriveTrashedOnly") == 0) {
        if (!s->trashed_seen) s->drive_trashed_only = parse_yes(value);
        s->trashed_seen = TRUE;
    } else if (_wcsicmp(key, L"VersionAt") == 0) {
        if (!s->version_at_seen && value[0] != L'\0') {
            s->version_at_auto = FALSE;
            resolve_remote_patterns(s, key, value, ini_path, s->version_at);
        }
        s->version_at_seen = TRUE;
    } else if (_wcsicmp(key, L"DriveExportFormats") == 0) {
        if (!s->formats_seen) resolve_export_formats(s, value, ini_path);
        s->formats_seen = TRUE;
    }
    if (_wcsicmp(key, L"PasswordCommand") != 0) return;
    if (s->command_seen) return;
    s->command_seen = TRUE;
    if (value[0] != L'\0') resolve_password_command(s, value, unquoted, ini_path, s->password_command);
}

/* The SectionSettings of `alias` in `list` (count entries), appended when missing; NULL when out of memory */
static SectionSettings* section_settings_for(SectionSettings** list, size_t* count, size_t* cap, const WCHAR* alias) {
    for (size_t i = 0; i < *count; ++i) {
        if (_wcsicmp((*list)[i].alias, alias) == 0) return &(*list)[i];
    }
    if (*count == *cap) {
        size_t new_cap = *cap ? *cap * 2 : 4;
        SectionSettings* grown = (SectionSettings*)realloc(*list, new_cap * sizeof(SectionSettings));
        if (!grown) return NULL;
        *list = grown;
        *cap  = new_cap;
    }
    SectionSettings* s = &(*list)[(*count)++];
    memset(s, 0, sizeof(*s));
    s->low_level_retries = -1; /* rclone's default */
    s->version_at_auto   = TRUE;
    wcsncpy_s(s->alias, MAX_PATH, alias, _TRUNCATE);
    return s;
}

/* Copies the section's settings into the configuration of the same alias, if there is one */
static void apply_section_settings(PluginConfig* config, const SectionSettings* s) {
    for (size_t i = 0; i < config->config_count; ++i) {
        RcloneConfigEntry* e = &config->configs[i];
        if (_wcsicmp(e->alias, s->alias) != 0) continue;
        wcscpy_s(e->password_command, CONFIG_MAX_PATH, s->password_command);
        wcscpy_s(e->server_modtime, CONFIG_MAX_PATH, s->server_modtime);
        wcscpy_s(e->no_modtime, CONFIG_MAX_PATH, s->no_modtime);
        e->connect_timeout_s    = s->connect_timeout_s;
        e->low_level_retries    = s->low_level_retries;
        e->drive_skip_gdocs     = s->drive_skip_gdocs;
        e->drive_skip_shortcuts = s->drive_skip_shortcuts;
        e->drive_shared_with_me = s->drive_shared_with_me;
        e->drive_trashed_only   = s->drive_trashed_only;
        wcscpy_s(e->drive_export_formats, _countof(e->drive_export_formats), s->drive_export_formats);
        e->version_at_auto = s->version_at_auto;
        wcscpy_s(e->version_at, CONFIG_MAX_PATH, s->version_at);
        if (e->settings_error[0] == L'\0') wcscpy_s(e->settings_error, CONFIG_ERROR_CHARS, s->error);
        return;
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Loading                                                                                    */
/* ------------------------------------------------------------------------------------------ */

/* Appends the configuration `alias` (its path resolved, or the reason why not); FALSE when out of memory */
static BOOL add_config_entry(PluginConfig* config, size_t* capacity, const WCHAR* alias, const WCHAR* path) {
    if (config->config_count >= *capacity) {
        size_t new_cap = *capacity ? *capacity * 2 : 4;
        RcloneConfigEntry* grown = (RcloneConfigEntry*)realloc(config->configs, new_cap * sizeof(RcloneConfigEntry));
        if (!grown) return FALSE;
        config->configs = grown;
        *capacity       = new_cap;
    }
    RcloneConfigEntry* e = &config->configs[config->config_count++];
    memset(e, 0, sizeof(*e));
    e->low_level_retries = -1; /* rclone's default */
    e->version_at_auto   = TRUE;
    wcscpy_s(e->alias, MAX_PATH, alias);
    if (path) {
        resolve_setting_file(alias, L"[Configs]", path, config->ini_path, e->path, CONFIG_MAX_PATH, e->settings_error);
    }
    return TRUE;
}

/* TRUE for an alias that can be a folder name: no character Windows refuses, not ending in '.' or ' ' */
static BOOL is_usable_alias(const WCHAR* alias) {
    size_t len = wcslen(alias);
    return is_valid_alias(alias) && len < MAX_PATH && alias[len - 1] != L'.' && alias[len - 1] != L' ';
}

BOOL config_load_from_file(const WCHAR* ini_path, PluginConfig* out_config) {
    if (!out_config) return FALSE;
    memset(out_config, 0, sizeof(PluginConfig));
    wcsncpy_s(out_config->root_name, MAX_PATH, CONFIG_DEFAULT_ROOT_NAME, _TRUNCATE);
    out_config->password_timeout_s = CONFIG_DEFAULT_PASSWORD_TIMEOUT_S;
    out_config->listing_cache_s    = CONFIG_DEFAULT_LISTING_CACHE_S;
    out_config->connection_log     = TRUE;
    size_t capacity = 0;

    BOOL loaded = FALSE;
    WCHAR* ini_text = NULL;
    if (ini_path && ini_path[0] != L'\0') {
        /* Normalize the INI path (a relative one is resolved against the current directory) */
        if (GetFullPathNameW(ini_path, CONFIG_MAX_PATH, out_config->ini_path, NULL) == 0) {
            wcsncpy_s(out_config->ini_path, CONFIG_MAX_PATH, ini_path, _TRUNCATE);
        }
        ini_text = file_exists(out_config->ini_path) ? read_ini_text(out_config->ini_path) : NULL;
    }
    config_resolve_rclone_path(ini_text ? out_config->ini_path : NULL, out_config->rclone_path, CONFIG_MAX_PATH,
                               out_config->rclone_path_error, CONFIG_ERROR_CHARS);

    BOOL root_name_seen = FALSE, log_path_seen = FALSE, timeout_seen = FALSE, reset_seen = FALSE;
    BOOL cache_seen = FALSE, connection_log_seen = FALSE, csv_separator_seen = FALSE;
    SectionSettings* sections = NULL; /* [Config: <alias>] sections, applied at the end */
    size_t section_count = 0, section_cap = 0;
    IniReader reader = {ini_text, NULL, 0};
    WCHAR *key = NULL, *value = NULL;
    while (ini_text && ini_next_entry(&reader, &key, &value)) {
        if (ini_in_section(&reader, L"Settings")) {
            /* First occurrence of each key wins; an unusable value keeps the default */
            DWORD number = 0;
            if (_wcsicmp(key, L"RootName") == 0) {
                if (!root_name_seen && is_usable_alias(value)) wcscpy_s(out_config->root_name, MAX_PATH, value);
                root_name_seen = TRUE;
            } else if (_wcsicmp(key, L"PasswordTimeoutSeconds") == 0) {
                if (!timeout_seen && parse_decimal(value, &number)) out_config->password_timeout_s = number;
                timeout_seen = TRUE;
            } else if (_wcsicmp(key, L"PasswordTimeoutResetOnUse") == 0) {
                if (!reset_seen) out_config->password_timeout_reset_on_use = parse_yes(value);
                reset_seen = TRUE;
            } else if (_wcsicmp(key, L"ListingCacheSeconds") == 0) {
                if (!cache_seen && parse_decimal(value, &number)) out_config->listing_cache_s = number;
                cache_seen = TRUE;
            } else if (_wcsicmp(key, L"ConnectionLog") == 0) {
                if (!connection_log_seen) out_config->connection_log = !parse_no(value);
                connection_log_seen = TRUE;
            } else if (_wcsicmp(key, L"CsvSeparator") == 0) {
                if (!csv_separator_seen) {
                    if (wcscmp(value, L",") == 0 || wcscmp(value, L";") == 0 || wcscmp(value, L"|") == 0) {
                        out_config->csv_separator = (char)value[0];
                    } else if (_wcsicmp(value, L"tab") == 0) {
                        out_config->csv_separator = '\t';
                    }
                }
                csv_separator_seen = TRUE;
            }
            continue;
        }
        if (ini_in_section(&reader, L"Logging") && _wcsicmp(key, L"LogPath") == 0) {
            /* First occurrence wins; an over-long path leaves logging off */
            if (!log_path_seen && wcslen(value) < CONFIG_MAX_PATH) {
                wcsncpy_s(out_config->log_path, CONFIG_MAX_PATH, value, _TRUNCATE);
            }
            log_path_seen = TRUE;
            continue;
        }
        if (reader.section && starts_with_icase(reader.section, CONFIG_SECTION_PREFIX)) {
            WCHAR section_alias[MAX_PATH];
            const WCHAR* name = reader.section + wcslen(CONFIG_SECTION_PREFIX);
            if (wcslen(name) >= MAX_PATH) continue;
            wcscpy_s(section_alias, MAX_PATH, name);
            trim_whitespace(section_alias);
            if (section_alias[0] == L'\0') continue;
            SectionSettings* s = section_settings_for(&sections, &section_count, &section_cap, section_alias);
            if (!s) goto out_of_memory;
            read_section_setting(s, key, value, reader.unquoted, out_config->ini_path);
            continue;
        }
        if (!ini_in_section(&reader, L"Configs")) continue;
        strip_quotes(key);
        trim_whitespace(key);
        /* An unusable alias or an empty path is skipped; a repeated alias keeps its first line */
        if (!is_usable_alias(key) || value[0] == L'\0' || config_find(out_config, key)) continue;
        if (!add_config_entry(out_config, &capacity, key, value)) goto out_of_memory;
    }
    loaded = ini_text != NULL;

    /* Without [Configs]: one folder for the configuration file rclone finds itself */
    if (out_config->config_count == 0 && !add_config_entry(out_config, &capacity, CONFIG_DEFAULT_ALIAS, NULL)) {
        goto out_of_memory;
    }
    /* After the whole file: a section may come before the configuration's line in [Configs] */
    for (size_t i = 0; i < section_count; ++i) apply_section_settings(out_config, &sections[i]);
    free(sections);
    free(ini_text);
    return loaded;

out_of_memory:
    free(sections);
    free(ini_text);
    config_free(out_config);
    return FALSE;
}

BOOL config_load(PluginConfig* out_config) {
    if (!out_config) return FALSE;
    memset(out_config, 0, sizeof(PluginConfig));

    WCHAR resolved_ini[CONFIG_MAX_PATH] = {0};
    config_resolve_ini_path(resolved_ini, CONFIG_MAX_PATH);
    BOOL ok = config_load_from_file(resolved_ini, out_config);
    log_configure(out_config->log_path);
    return ok;
}

const RcloneConfigEntry* config_find(const PluginConfig* config, const WCHAR* alias) {
    if (!config || !config->configs || !alias || alias[0] == L'\0') return NULL;
    for (size_t i = 0; i < config->config_count; ++i) {
        if (_wcsicmp(config->configs[i].alias, alias) == 0) return &config->configs[i];
    }
    return NULL;
}

void config_free(PluginConfig* config) {
    if (!config) return;
    free(config->configs);
    memset(config, 0, sizeof(PluginConfig));
}

/* One UTF-16 unit of each compared ignoring case, as the file system compares names */
static BOOL same_char_ignoring_case(WCHAR a, WCHAR b) {
    return a == b || CompareStringOrdinal(&a, 1, &b, 1, TRUE) == CSTR_EQUAL;
}

BOOL config_wildcard_match(const WCHAR* pattern, size_t pattern_len, const WCHAR* name) {
    size_t p = 0, n = 0;
    size_t star = (size_t)-1, star_name = 0; /* The last '*' seen and where in `name` it stands for nothing */
    while (name[n] != L'\0') {
        if (p < pattern_len && pattern[p] == L'*') {
            star      = p++;
            star_name = n;
        } else if (p < pattern_len && (pattern[p] == L'?' || same_char_ignoring_case(pattern[p], name[n]))) {
            ++p;
            ++n;
        } else if (star != (size_t)-1) {
            /* The last '*' takes one more character; earlier ones never need to (no backtracking past it) */
            p = star + 1;
            n = ++star_name;
        } else {
            return FALSE;
        }
    }
    while (p < pattern_len && pattern[p] == L'*') ++p;
    return p == pattern_len;
}

BOOL config_remote_matches(const WCHAR* patterns, const WCHAR* remote) {
    if (!patterns || !remote || remote[0] == L'\0') return FALSE;
    for (const WCHAR* p = patterns; *p;) {
        const WCHAR* comma = wcschr(p, L',');
        size_t len         = comma ? (size_t)(comma - p) : wcslen(p);
        if (config_wildcard_match(p, len, remote)) return TRUE;
        if (!comma) break;
        p = comma + 1;
    }
    return FALSE;
}
