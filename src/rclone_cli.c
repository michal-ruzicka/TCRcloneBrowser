#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "rclone_cli.h"
#include "fsplugin.h"
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#define _CRTDBG_MAP_ALLOC
#include <stdlib.h>
#include <crtdbg.h>
#else
#include <stdlib.h>
#endif
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include "json.h"
#include "config.h"
#include "listing.h"
#include "log.h"

/* Maximum accepted WFX path length in UTF-16 units (Total Commander allows 1023) */
#define MAX_WFX_PATH 1024
/* "<remote>:" and a WFX path */
#define MAX_REMOTE_PATH (MAX_WFX_PATH + MAX_PATH + 2)
/* CreateProcessW command line limit in UTF-16 units */
#define MAX_CMDLINE_CHARS 32767
/* Buffer size requested for the child's stdout pipe */
#define STDOUT_PIPE_BYTES (1024u * 1024u)
/* Poll interval for the cancellation callback while rclone is running */
#define CANCEL_POLL_MS 100
/* Output of `listremotes` and `lsjson --stat` kept at most (a listing is streamed instead) */
#define SMALL_OUTPUT_MAX_BYTES (16u * 1024u * 1024u)

/* ------------------------------------------------------------------------------------------ */
/* Small helpers                                                                              */
/* ------------------------------------------------------------------------------------------ */

/* Converts UTF-8 to UTF-16, truncating (never failing) when dst is too small */
static void utf8_to_wide_trunc(const char* src, WCHAR* dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = L'\0';
    if (!src) return;

    size_t len = strlen(src);
    if (len > cap - 1) {
        len = cap - 1;
        /* Cut before a character, not inside it, which would end the text in U+FFFD */
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) --len;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, src, (int)len, dst, (int)(cap - 1));
    dst[n > 0 ? n : 0] = L'\0';
}

/* A macro, not a function: /analyze (C6387) then sees the NULL test where the string is used */
#define has_text(s) ((s) != NULL && (s)[0] != L'\0')

typedef enum {
    PWC_PLAIN = 0,
    PWC_SPACE,
    PWC_TAB,
    PWC_LINE_BREAK,
    PWC_CONTROL,
    PWC_NBSP,
    PWC_UNUSUAL_SPACE,
    PWC_INVISIBLE,
    PWC_COUNT
} PasswordCharClass;

static PasswordCharClass classify_password_char(WCHAR c) {
    if (c == L' ') return PWC_SPACE;
    if (c == L'\t') return PWC_TAB;
    if (c == L'\r' || c == L'\n' || c == 0x0B || c == 0x0C || c == 0x85 || c == 0x2028 || c == 0x2029) {
        return PWC_LINE_BREAK;
    }
    if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) return PWC_CONTROL;
    if (c == 0xA0 || c == 0x2007 || c == 0x202F) return PWC_NBSP;
    if (c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x205F || c == 0x3000) return PWC_UNUSUAL_SPACE;
    if (c == 0xAD || c == 0x180E || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) ||
        (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF) {
        return PWC_INVISIBLE;
    }
    return PWC_PLAIN;
}

static const WCHAR* const kPasswordCharNames[PWC_COUNT] = {
    L"", L"a space", L"a tab", L"a line break", L"a control character", L"a non-breaking space",
    L"an unusual space character", L"an invisible character (such as a zero-width space)"
};

/* Appends "; <verb> <name>" (truncating, never failing) */
static void append_phrase(WCHAR* out, size_t cap, const WCHAR* verb, PasswordCharClass cls) {
    size_t len = wcslen(out);
    if (len + 1 >= cap) return;
    _snwprintf_s(out + len, cap - len, _TRUNCATE, L"%ls%ls %ls", len > 0 ? L"; " : L"", verb,
                 kPasswordCharNames[cls]);
}

BOOL rclone_describe_password(const WCHAR* password, WCHAR* out, size_t cap) {
    if (!out || cap == 0) return FALSE;
    out[0] = L'\0';
    size_t n = password ? wcslen(password) : 0;
    if (n == 0) return FALSE;

    PasswordCharClass first = classify_password_char(password[0]);
    PasswordCharClass last  = n > 1 ? classify_password_char(password[n - 1]) : PWC_PLAIN;
    BOOL inner[PWC_COUNT]   = {FALSE};
    for (size_t i = 1; i + 1 < n; ++i) {
        inner[classify_password_char(password[i])] = TRUE;
    }

    if (first != PWC_PLAIN) append_phrase(out, cap, L"starts with", first);
    if (last != PWC_PLAIN) append_phrase(out, cap, L"ends with", last);
    for (int cls = PWC_TAB; cls < PWC_COUNT; ++cls) { /* Inner ordinary spaces are fine */
        if (inner[cls] && cls != (int)first && cls != (int)last) {
            append_phrase(out, cap, L"contains", (PasswordCharClass)cls);
        }
    }
    return out[0] != L'\0';
}

WCHAR* rclone_quote_arg(const WCHAR* arg) {
    if (!arg) return NULL;

    /* Worst case: every character doubled (quotes/backslashes) plus 2 quotes and NUL */
    WCHAR* out = (WCHAR*)malloc((wcslen(arg) * 2 + 3) * sizeof(WCHAR));
    if (!out) return NULL;

    size_t o = 0;
    out[o++] = L'"';
    for (size_t i = 0;;) {
        size_t backslashes = 0;
        while (arg[i] == L'\\') {
            backslashes++;
            i++;
        }
        if (arg[i] == L'\0') { /* Backslashes before the closing quote must be doubled */
            for (size_t k = 0; k < backslashes * 2; ++k) out[o++] = L'\\';
            break;
        }
        if (arg[i] == L'"') { /* Backslashes before an embedded quote are doubled, quote escaped */
            for (size_t k = 0; k < backslashes * 2 + 1; ++k) out[o++] = L'\\';
        } else {
            for (size_t k = 0; k < backslashes; ++k) out[o++] = L'\\';
        }
        out[o++] = arg[i++];
    }
    out[o++] = L'"';
    out[o] = L'\0';
    return out;
}

/* One component (len UTF-16 units) as UTF-8 into out; FALSE when it does not convert or fit */
static BOOL component_utf8(const WCHAR* comp, size_t len, char* out, size_t cap, size_t* out_len) {
    int n = len == 0 ? 0 : WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, comp, (int)len, out, (int)cap - 1, NULL, NULL);
    if (n <= 0) return FALSE;
    out[n]   = '\0';
    *out_len = (size_t)n;
    return TRUE;
}

BOOL rclone_remote_path(const WCHAR* remote, const WCHAR* subpath, WCHAR* out, size_t cap) {
    if (!remote || !out || cap == 0) return FALSE;
    out[0] = L'\0';
    char name[LISTING_NAME_BYTES];
    size_t name_len = 0;
    if (!component_utf8(remote, wcslen(remote), name, sizeof(name), &name_len) ||
        !listing_remote_name_valid(name, name_len)) {
        return FALSE;
    }
    size_t o = wcslen(remote);
    if (o + 2 > cap) return FALSE;
    wmemcpy(out, remote, o);
    out[o++] = L':';
    out[o]   = L'\0';

    BOOL first = TRUE;
    for (const WCHAR* p = subpath ? subpath : L""; *p != L'\0';) {
        while (*p == L'\\') p++;
        const WCHAR* start = p;
        while (*p != L'\0' && *p != L'\\') p++;
        size_t len = (size_t)(p - start);
        if (len == 0) break;
        char comp[LISTING_NAME_BYTES];
        size_t comp_len = 0;
        if (len >= MAX_PATH || !component_utf8(start, len, comp, sizeof(comp), &comp_len) ||
            !listing_name_usable(comp, comp_len) || o + len + 2 > cap) {
            out[0] = L'\0';
            return FALSE;
        }
        if (!first) out[o++] = L'/';
        wmemcpy(out + o, start, len);
        o += len;
        out[o] = L'\0';
        first  = FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* Child process execution                                                                    */
/* ------------------------------------------------------------------------------------------ */

/* Growable NUL-terminated byte buffer used to capture the child's output streams */
typedef struct {
    char* data;
    size_t len;
    size_t cap;
} ByteBuf;

/* Makes room for n more bytes plus the terminating NUL */
static BOOL bytebuf_reserve(ByteBuf* b, size_t n) {
    if (b->len + n + 1 > b->cap) {
        if (n > SIZE_MAX / 2 - b->len) return FALSE; /* The doubling below would wrap around */
        size_t new_cap = b->cap ? b->cap : 4096;
        while (b->len + n + 1 > new_cap) new_cap *= 2;
        char* p = (char*)realloc(b->data, new_cap);
        if (!p) return FALSE;
        b->data = p;
        b->cap  = new_cap;
    }
    return TRUE;
}

static BOOL bytebuf_append(ByteBuf* b, const char* src, size_t n) {
    if (!bytebuf_reserve(b, n)) return FALSE;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return TRUE;
}

/*
 * Moves the bytes currently available in a pipe into buf, at most DRAIN_SLICE_BYTES per call so that
 * the caller still checks the timeout and ESC while a child floods its output. Sets *eof once the
 * pipe is closed. Beyond `keep_max` bytes in buf (0: no limit) the rest is read and dropped; every
 * byte read, kept or not, is added to *total.
 */
#define DRAIN_SLICE_BYTES (1024u * 1024u)
#define DRAIN_READ_BYTES  (64u * 1024u) /* At most per ReadFile, straight into the buffer */
#define STDERR_KEEP_BYTES (1024u * 1024u)       /* Enough for any error message; the rest is read and dropped */
#define STREAM_LINE_MAX_BYTES (16u * 1024u * 1024u) /* A streamed stdout line longer than this fails the command */
static BOOL drain_pipe(HANDLE pipe, ByteBuf* buf, BOOL* eof, size_t keep_max, size_t* total) {
    char discard[4096];
    for (size_t taken = 0; !*eof && taken < DRAIN_SLICE_BYTES;) {
        DWORD avail = 0;
        DWORD got = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL)) {
            *eof = TRUE; /* ERROR_BROKEN_PIPE: writer closed */
            break;
        }
        if (avail == 0) break;
        BOOL keep = keep_max == 0 || buf->len < keep_max;
        DWORD want = avail < DRAIN_READ_BYTES ? avail : DRAIN_READ_BYTES;
        if (!keep && want > sizeof(discard)) want = (DWORD)sizeof(discard);
        if (keep && !bytebuf_reserve(buf, want)) return FALSE;
        if (!ReadFile(pipe, keep ? buf->data + buf->len : discard, want, &got, NULL) || got == 0) {
            *eof = TRUE;
            break;
        }
        if (keep) {
            buf->len += got;
            buf->data[buf->len] = '\0';
        }
        taken += got;
        *total += got;
    }
    return TRUE;
}

static BOOL starts_with_env_key(const WCHAR* entry, const WCHAR* prefix) {
    return _wcsnicmp(entry, prefix, wcslen(prefix)) == 0;
}

/*
 * Builds a UTF-16 environment block: the parent environment (Go needs SystemRoot, APPDATA, TEMP...)
 * without any RCLONE_* variable, plus the configuration password as RcloneAccess describes it. The
 * caller must wipe the block with SecureZeroMemory before releasing it.
 */
static WCHAR* build_child_environment(const RcloneAccess* access, size_t* out_chars) {
    *out_chars = 0;
    const struct {
        const WCHAR* name;
        const WCHAR* value;
    } vars[] = {
        {L"RCLONE_CONFIG_PASS", access ? access->password : NULL},
        {L"RCLONE_PASSWORD_COMMAND", access ? access->password_command : NULL},
    };
    LPWCH parent_env = GetEnvironmentStringsW();
    size_t total_cap = 1; /* Block terminator */

    for (const WCHAR* p = parent_env; p && *p != L'\0'; p += wcslen(p) + 1) {
        total_cap += wcslen(p) + 1;
    }
    for (size_t i = 0; i < _countof(vars); ++i) {
        if (has_text(vars[i].value)) total_cap += wcslen(vars[i].name) + 1 + wcslen(vars[i].value) + 1;
    }

    WCHAR* block = (WCHAR*)calloc(total_cap, sizeof(WCHAR));
    if (!block) {
        if (parent_env) FreeEnvironmentStringsW(parent_env);
        return NULL;
    }

    size_t offset = 0;
    for (const WCHAR* p = parent_env; p && *p != L'\0'; p += wcslen(p) + 1) {
        if (!starts_with_env_key(p, L"RCLONE_")) {
            size_t len = wcslen(p) + 1;
            wmemcpy(block + offset, p, len);
            offset += len;
        }
    }
    if (parent_env) FreeEnvironmentStringsW(parent_env);

    for (size_t i = 0; i < _countof(vars); ++i) {
        if (!has_text(vars[i].value)) continue;
        int n = swprintf_s(block + offset, total_cap - offset, L"%ls=%ls", vars[i].name, vars[i].value);
        if (n < 0) {
            SecureZeroMemory(block, total_cap * sizeof(WCHAR));
            free(block);
            return NULL;
        }
        offset += (size_t)n + 1;
    }

    block[offset++] = L'\0'; /* Block terminator */
    *out_chars = offset;
    return block;
}

/* ------------------------------------------------------------------------------------------ */
/* Diagnostic log (off unless [Logging] LogPath is set). Never logs the password itself.      */
/* ------------------------------------------------------------------------------------------ */

static const WCHAR* result_name(RcloneResult r) {
    switch (r) {
        case RCLONE_OK: return L"OK";
        case RCLONE_ERR_INVALID_ARG: return L"invalid argument";
        case RCLONE_ERR_SPAWN_FAILED: return L"rclone.exe could not be started";
        case RCLONE_ERR_OUT_OF_MEMORY: return L"out of memory";
        case RCLONE_ERR_PASSWORD_NEEDED: return L"the configuration is encrypted and no password was given";
        case RCLONE_ERR_WRONG_PASSWORD: return L"wrong configuration password";
        case RCLONE_ERR_PATH_NOT_FOUND: return L"not found";
        case RCLONE_ERR_NOT_A_FILE: return L"a folder, not a file";
        case RCLONE_ERR_CLI_FAILED: return L"rclone failed";
        case RCLONE_ERR_JSON_PARSE: return L"unexpected rclone output";
        case RCLONE_ERR_TOO_MANY: return L"too many entries";
        case RCLONE_ERR_LOCAL_WRITE: return L"local write failed";
        case RCLONE_ERR_TIMEOUT: return L"timeout";
        case RCLONE_ERR_CANCELLED: return L"cancelled";
    }
    return L"unknown";
}

/* Logs the command about to run and how the configuration password is given (its length only) */
static void log_rclone_start(const WCHAR* cmd_line, const RcloneAccess* access) {
    if (!log_enabled()) return;
    log_write(L"rclone run: %ls", cmd_line);
    if (!access) return;
    if (has_text(access->password)) {
        log_write(L"  RCLONE_CONFIG_PASS: %u characters", (unsigned)wcslen(access->password));
    }
    if (has_text(access->password_command)) log_write(L"  RCLONE_PASSWORD_COMMAND: %ls", access->password_command);
}

/* Logs how a run ended, with rclone's stderr (line breaks shown as " | ") */
static void log_rclone_end(RcloneResult result, BOOL exited, DWORD exit_code, ULONGLONG start, const ByteBuf* err) {
    if (!log_enabled()) return;
    ULONGLONG ms = GetTickCount64() - start;
    if (exited) {
        log_write(L"  exit code %lu after %llu ms: %ls", exit_code, ms, result_name(result));
    } else {
        log_write(L"  ended after %llu ms: %ls", ms, result_name(result));
    }
    if (err && err->data && err->len > 0) {
        WCHAR text[LOG_MAX_LINE - 128];
        utf8_to_wide_trunc(err->data, text, _countof(text));
        WCHAR flat[LOG_MAX_LINE - 128];
        size_t o = 0;
        for (const WCHAR* p = text; *p && o + 4 < _countof(flat); ++p) {
            if (*p == L'\r') continue;
            if (*p == L'\n') {
                if (p[1] != L'\0') {
                    flat[o++] = L' ';
                    flat[o++] = L'|';
                    flat[o++] = L' ';
                }
                continue;
            }
            flat[o++] = *p;
        }
        flat[o] = L'\0';
        log_write(L"  stderr: %ls", flat);
    }
}

/*
 * A job object that ends every process in it when its last handle is closed, with `process` in it,
 * or NULL when that is not possible (Windows 7 inside another job that allows no nesting); the
 * caller then has the process alone to terminate
 */
static HANDLE contain_in_job(HANDLE process) {
    HANDLE job = CreateJobObjectW(NULL, NULL); /* Not inheritable */
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof(limits));
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        AssignProcessToJobObject(job, process)) {
        return job;
    }
    log_write(L"  rclone runs outside a job object (Windows error %lu): processes it starts may outlive it",
              GetLastError());
    if (job) CloseHandle(job);
    return NULL;
}

/*
 * Closes the job of an rclone that has ended, and with it whatever rclone left running. The
 * exception is an rclone that exited by itself (`exited`) after running a password command: gpg
 * starts gpg-agent in the background, which remembers the passphrase and is meant to stay, as it
 * does when rclone runs outside the plugin. Allowing breakaway instead (JOB_OBJECT_LIMIT_BREAKAWAY_OK)
 * would not do: GnuPG 2.2 and 2.4 ask for it, 2.5 does not, and a pinentry would survive ESC.
 */
static void close_job(HANDLE job, const RcloneAccess* access, BOOL exited) {
    if (!job) return;
    if (exited && access && has_text(access->password_command)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
        memset(&limits, 0, sizeof(limits)); /* No KILL_ON_JOB_CLOSE any more */
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            log_write(L"  What the password command left running ends with rclone (Windows error %lu)", GetLastError());
        }
    }
    CloseHandle(job);
}

/* Ends rclone and, with a job, every process it started (a password command, ssh) */
static void terminate_tree(HANDLE job, HANDLE process) {
    if (!job || !TerminateJobObject(job, 1)) TerminateProcess(process, 1);
    WaitForSingleObject(process, 5000);
}

/*
 * The folder of `exe` (with its trailing separator dropped) for the child's current directory:
 * never the panel's folder, which Total Commander's current directory follows. rclone resolves a
 * local remote's relative path against it.
 */
static BOOL exe_folder(const WCHAR* exe, WCHAR* out, size_t cap) {
    const WCHAR* sep = wcsrchr(exe, L'\\');
    if (!sep) return FALSE;
    size_t len = (size_t)(sep - exe);
    if (len == 0 || len + 2 > cap) return FALSE;
    wmemcpy(out, exe, len);
    out[len] = L'\0';
    if (len == 2 && out[1] == L':') wcscat_s(out, cap, L"\\"); /* "C:" alone means C:'s current folder */
    return TRUE;
}

/*
 * Starts cmd_line hidden with stdin=NUL and stdout/stderr redirected to two anonymous pipes.
 * rclone inherits only these three handles (PROC_THREAD_ATTRIBUTE_HANDLE_LIST), never unrelated
 * inheritable handles of Total Commander. The list does not protect the other direction: a child
 * another thread of the host starts with bInheritHandles in the meantime can inherit the write
 * ends and keep them open. That is harmless only because collect_output() and the copy loop end
 * when rclone exits, not at EOF; keep it that way.
 *
 * rclone starts suspended and runs only once it is in its own job object (*out_job, NULL if that
 * failed; see contain_in_job), so everything it starts is in the job too: terminate_tree() ends
 * them all on ESC or a timeout, close_job() ends what is left once rclone has exited (except
 * after a password command), and Total Commander exiting closes the handle as well.
 */
static BOOL spawn_hidden(
    WCHAR* cmd_line,
    WCHAR* env_block,
    const WCHAR* current_dir,
    HANDLE* out_read,
    HANDLE* err_read,
    PROCESS_INFORMATION* pi,
    HANDLE* out_job
) {
    *out_job = NULL;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    HANDLE in_nul = INVALID_HANDLE_VALUE;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    BOOL attrs_ready = FALSE;
    BOOL ok = FALSE;

    if (!CreatePipe(&out_r, &out_w, &sa, STDOUT_PIPE_BYTES) || !CreatePipe(&err_r, &err_w, &sa, 0)) goto done;
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    in_nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (in_nul == INVALID_HANDLE_VALUE) goto done;

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size); /* Fails by design: size query */
    attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) goto done;
    attrs_ready = TRUE;

    HANDLE inherit[3] = {in_nul, out_w, err_w};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                   sizeof(inherit), NULL, NULL)) {
        goto done;
    }

    STARTUPINFOEXW si;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb          = sizeof(si);
    si.StartupInfo.dwFlags     = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput   = in_nul;
    si.StartupInfo.hStdOutput  = out_w;
    si.StartupInfo.hStdError   = err_w;
    si.lpAttributeList         = attrs;

    memset(pi, 0, sizeof(*pi));
    ok = CreateProcessW(NULL, cmd_line, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED,
                        env_block, current_dir, &si.StartupInfo, pi);
    if (ok) {
        *out_job = contain_in_job(pi->hProcess);
        ResumeThread(pi->hThread);
    }

done:
    if (attrs_ready) DeleteProcThreadAttributeList(attrs);
    free(attrs);
    /* Child-side ends must be closed in the parent so EOF is observable */
    if (out_w) CloseHandle(out_w);
    if (err_w) CloseHandle(err_w);
    if (in_nul != INVALID_HANDLE_VALUE) CloseHandle(in_nul);
    if (ok) {
        *out_read = out_r;
        *err_read = err_r;
    } else {
        if (out_r) CloseHandle(out_r);
        if (err_r) CloseHandle(err_r);
    }
    return ok;
}

/*
 * Passes the complete lines in `buf` to `proc` and drops them from the buffer (all of it when the
 * child has exited, `last`), so a streamed stdout never grows beyond one line
 */
static RcloneResult deliver_lines(ByteBuf* buf, RcloneLineProc proc, void* ctx, BOOL last) {
    size_t start = 0;
    for (;;) {
        const char* nl = (const char*)memchr(buf->data + start, '\n', buf->len - start);
        if (!nl) break;
        size_t len = (size_t)(nl - (buf->data + start));
        RcloneResult r = proc(buf->data + start, len, ctx);
        if (r != RCLONE_OK) return r;
        start += len + 1;
    }
    if (last && start < buf->len) {
        RcloneResult r = proc(buf->data + start, buf->len - start, ctx);
        if (r != RCLONE_OK) return r;
        start = buf->len;
    }
    if (start > 0) {
        memmove(buf->data, buf->data + start, buf->len - start);
        buf->len -= start;
        buf->data[buf->len] = '\0';
    }
    return RCLONE_OK;
}

/*
 * Reads both pipes until the child exits (no deadlock if one stream fills up), honouring the
 * optional timeout and cancellation callback. The child is NOT terminated here. Without a line
 * consumer, stdout beyond SMALL_OUTPUT_MAX_BYTES fails the command (RCLONE_ERR_OUT_OF_MEMORY).
 */
static RcloneResult collect_output(
    HANDLE process,
    HANDLE out_pipe,
    HANDLE err_pipe,
    const RcloneExecOptions* options,
    ByteBuf* out,
    ByteBuf* err
) {
    ULONGLONG start = GetTickCount64();
    ULONGLONG last_poll = start;
    BOOL out_eof = FALSE, err_eof = FALSE;
    RcloneLineProc line_proc = options ? options->line_proc : NULL;

    for (BOOL exited = FALSE;;) {
        size_t got = 0; /* Bytes read in this pass, also those of stderr beyond STDERR_KEEP_BYTES */
        if (!drain_pipe(out_pipe, out, &out_eof, 0, &got) ||
            !drain_pipe(err_pipe, err, &err_eof, STDERR_KEEP_BYTES, &got)) {
            return RCLONE_ERR_OUT_OF_MEMORY;
        }
        BOOL got_data = got != 0;
        if (line_proc) {
            RcloneResult r = deliver_lines(out, line_proc, options->line_ctx, FALSE);
            if (r != RCLONE_OK) return r;
            if (out->len > STREAM_LINE_MAX_BYTES) return RCLONE_ERR_JSON_PARSE; /* No line is that long */
        } else if (out->len > SMALL_OUTPUT_MAX_BYTES) {
            return RCLONE_ERR_OUT_OF_MEMORY;
        }

        /*
         * After the exit, read on until the pipes hold nothing more (a slice is at most 1 MiB); the
         * timeout and ESC still apply, as a helper rclone started may hold the pipes and keep writing
         */
        if (exited) {
            if (!got_data) return line_proc ? deliver_lines(out, line_proc, options->line_ctx, TRUE) : RCLONE_OK;
        } else if (!got_data && WaitForSingleObject(process, 20) == WAIT_OBJECT_0) {
            /* Only sleep when idle; wake immediately when the child exits */
            exited = TRUE;
            continue;
        }

        if (options) {
            ULONGLONG now = GetTickCount64();
            if (options->timeout_ms != 0 && now - start >= options->timeout_ms) {
                return RCLONE_ERR_TIMEOUT;
            }
            if (options->cancel_proc && now - last_poll >= CANCEL_POLL_MS) {
                last_poll = now;
                if (options->cancel_proc(options->cancel_ctx)) return RCLONE_ERR_CANCELLED;
            }
        }
    }
}

/*
 * What rclone's JSON log (--use-json-log, one object per line on stderr) says went wrong: the
 * "msg" of the first "critical" line, else of the first "error" line, else of the first line with
 * any message. FALSE when stderr holds no such line.
 */
static BOOL find_log_message(const char* text, WCHAR* dst, size_t cap) {
    static const char* const kLevels[] = {"critical", "error", NULL};
    for (size_t level = 0; level < _countof(kLevels); ++level) {
        for (const char* line = text; line && *line != '\0';) {
            const char* next = strchr(line, '\n');
            size_t len = next ? (size_t)(next - line) : strlen(line);
            if (len > 0 && *line == '{') {
                JsonDoc* doc = json_parse(line, len);
                const char* lvl = json_string(json_object_get(json_root(doc), "level"));
                const char* msg = json_string(json_object_get(json_root(doc), "msg"));
                if (msg && msg[0] != '\0' && (!kLevels[level] || (lvl && strcmp(lvl, kLevels[level]) == 0))) {
                    utf8_to_wide_trunc(msg, dst, cap);
                    json_free(doc);
                    return TRUE;
                }
                json_free(doc);
            }
            line = next ? next + 1 : NULL;
        }
    }
    return FALSE;
}

/*
 * The failure rclone reports about the configuration file itself: a "critical" log line whose
 * message starts with "Failed to load config file" (config/config.go). Only that line is looked at,
 * so the name of a file on the remote, which may appear in other messages, cannot decide it.
 */
static RcloneResult config_failure(const char* text) {
    static const char kPrefix[] = "Failed to load config file";
    RcloneResult result = RCLONE_OK;
    for (const char* line = text; line && *line != '\0' && result == RCLONE_OK;) {
        const char* next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) : strlen(line);
        if (len > 0 && *line == '{') {
            JsonDoc* doc = json_parse(line, len);
            const char* lvl = json_string(json_object_get(json_root(doc), "level"));
            const char* msg = json_string(json_object_get(json_root(doc), "msg"));
            if (lvl && msg && strcmp(lvl, "critical") == 0 && strncmp(msg, kPrefix, sizeof(kPrefix) - 1) == 0) {
                if (strstr(msg, "not allowed to ask for password")) {
                    result = RCLONE_ERR_PASSWORD_NEEDED;
                } else if (strstr(msg, "unable to decrypt configuration")) {
                    result = RCLONE_ERR_WRONG_PASSWORD;
                } else {
                    result = RCLONE_ERR_CLI_FAILED;
                }
            }
            json_free(doc);
        }
        line = next ? next + 1 : NULL;
    }
    return result;
}

/*
 * The result of an rclone run that exited with `exit_code` != 0. Exit codes 3 and 4 are rclone's
 * "directory not found" and "file not found"; an unknown remote is a critical "didn't find section
 * in config file"; everything about the configuration file comes from config_failure().
 */
static RcloneResult classify_failure(DWORD exit_code, const char* err_text) {
    RcloneResult config = config_failure(err_text);
    if (config != RCLONE_OK) return config;
    if (exit_code == 3 || exit_code == 4) return RCLONE_ERR_PATH_NOT_FOUND;
    if (err_text && strstr(err_text, "\"level\":\"critical\"") && strstr(err_text, "didn't find section in config file")) {
        return RCLONE_ERR_PATH_NOT_FOUND;
    }
    return RCLONE_ERR_CLI_FAILED;
}

/*
 * Says which binary could not be started and why ("Cannot start C:\x\rclone.exe: The specified
 * executable is not a valid application for this OS platform. (Windows error 193)"); the reason is
 * in the system language
 */
static void describe_spawn_failure(const WCHAR* exe, DWORD error, WCHAR* dst, size_t cap) {
    if (!dst || cap == 0) return;
    WCHAR reason[256] = {0};
    /* Some texts name the file as %1 ("%1 is not a valid Win32 application."): fill in the path */
    DWORD_PTR inserts[9];
    for (size_t i = 0; i < _countof(inserts); ++i) inserts[i] = (DWORD_PTR)exe;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ARGUMENT_ARRAY, NULL, error, 0, reason,
                             _countof(reason), (va_list*)inserts);
    while (n > 0 && (reason[n - 1] == L'\r' || reason[n - 1] == L'\n' || reason[n - 1] == L' ')) {
        reason[--n] = L'\0';
    }
    if (n > 0) {
        _snwprintf_s(dst, cap, _TRUNCATE, L"Cannot start %ls: %ls (Windows error %lu)", exe, reason, error);
    } else {
        _snwprintf_s(dst, cap, _TRUNCATE, L"Cannot start %ls (Windows error %lu).", exe, error);
    }
    log_write(L"  %ls", dst);
}

/*
 * TRUE when `exe` may be handed to CreateProcessW; otherwise `err` says why. A path that is not
 * absolute would make CreateProcess search the current directory. A file without a PE header (the
 * "MZ" stub pointing at "PE\0\0") is not a Windows program: 64-bit Windows would take it for a
 * 16-bit DOS program and show its modal "Unsupported 16-Bit Application" dialog, which stops the
 * calling thread until someone clicks it. A file that cannot be opened is left to CreateProcessW,
 * which reports why.
 */
static BOOL exe_startable(const WCHAR* exe, WCHAR* err, size_t err_capacity) {
    if (!config_is_absolute_path(exe)) {
        describe_spawn_failure(exe, ERROR_BAD_PATHNAME, err, err_capacity);
        return FALSE;
    }
    HANDLE h = CreateFileW(exe, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return TRUE;
    BYTE dos[64];
    BYTE signature[4];
    DWORD got = 0;
    BOOL is_pe = FALSE;
    if (ReadFile(h, dos, sizeof(dos), &got, NULL) && got == sizeof(dos) && dos[0] == 'M' && dos[1] == 'Z') {
        LONG pe_offset = 0;
        memcpy(&pe_offset, dos + 0x3C, sizeof(pe_offset));
        LARGE_INTEGER at;
        at.QuadPart = pe_offset;
        is_pe = pe_offset > 0 && SetFilePointerEx(h, at, NULL, FILE_BEGIN) &&
                ReadFile(h, signature, sizeof(signature), &got, NULL) && got == sizeof(signature) &&
                memcmp(signature, "PE\0\0", sizeof(signature)) == 0;
    }
    CloseHandle(h);
    if (!is_pe && err && err_capacity > 0) {
        _snwprintf_s(err, err_capacity, _TRUNCATE, L"Cannot start %ls: it is not a Windows program.", exe);
        log_write(L"  %ls", err);
    }
    return is_pe;
}

/* Builds a human-readable failure reason from rclone's streams (its JSON log preferred) */
static void build_error_message(const ByteBuf* out, const ByteBuf* err, WCHAR* dst, size_t cap) {
    if (err->data && find_log_message(err->data, dst, cap)) return;
    utf8_to_wide_trunc(err->len > 0 ? err->data : out->data, dst, cap);
    for (size_t n = wcslen(dst); n > 0 && (dst[n - 1] == L'\r' || dst[n - 1] == L'\n'); --n) {
        dst[n - 1] = L'\0';
    }
}

/*
 * The command line "<exe>" --config "<file>" --ask-password=false --use-json-log <args> on the
 * heap, or NULL (`*result` says why)
 */
/* "--no-modtime " when the run asks for it: an option of lsjson, not a global one */
static const WCHAR* no_modtime_arg(const RcloneAccess* access) {
    return (access && access->options && access->options->no_modtime) ? L"--no-modtime " : L"";
}

/* TRUE for "YYYY-MM-DDTHH:MM:SS.mmm999999Z" (timestamp_format_rclone: digits where the pattern has d) */
static BOOL version_at_valid(const WCHAR* t) {
    static const WCHAR pattern[] = L"dddd-dd-ddTdd:dd:dd.ddd999999Z";
    for (size_t i = 0; i < _countof(pattern); ++i) {
        if (pattern[i] == L'd' ? !(t[i] >= L'0' && t[i] <= L'9') : t[i] != pattern[i]) return FALSE;
    }
    return TRUE;
}

/* TRUE when `formats` is a list rclone takes for --drive-export-formats: letters, digits and ',' only */
static BOOL export_formats_valid(const WCHAR* formats) {
    for (const WCHAR* p = formats; *p; ++p) {
        if (!((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9') || *p == L',')) {
            return FALSE;
        }
    }
    return TRUE;
}

/*
 * The global options RcloneOptions asks for, each followed by a space, into `out`: only fixed option
 * names and numbers, and export formats checked again here. FALSE when `out` is too small or the
 * formats hold anything else (never passed on).
 */
static BOOL format_options(const RcloneOptions* o, WCHAR* out, size_t cap) {
    out[0] = L'\0';
    if (!o) return TRUE;
    size_t len = 0;
#define APPEND_OPTION(...)                                                                                             \
    do {                                                                                                               \
        int n_ = _snwprintf_s(out + len, cap - len, _TRUNCATE, __VA_ARGS__);                                          \
        if (n_ < 0) return FALSE;                                                                                      \
        len += (size_t)n_;                                                                                             \
    } while (0)
    if (o->server_modtime && !o->no_modtime) APPEND_OPTION(L"--use-server-modtime ");
    if (o->connect_timeout_s > 0) APPEND_OPTION(L"--contimeout %lus ", (unsigned long)o->connect_timeout_s);
    if (o->low_level_retries >= 0) APPEND_OPTION(L"--low-level-retries %d ", o->low_level_retries);
    if (o->drive_skip_gdocs) APPEND_OPTION(L"--drive-skip-gdocs ");
    if (o->drive_skip_shortcuts) APPEND_OPTION(L"--drive-skip-shortcuts ");
    if (o->drive_shared_with_me) APPEND_OPTION(L"--drive-shared-with-me ");
    if (o->drive_trashed_only) APPEND_OPTION(L"--drive-trashed-only ");
    if (o->drive_export_formats[0] != L'\0') {
        if (wcsnlen(o->drive_export_formats, RCLONE_EXPORT_FORMATS_CHARS) >= RCLONE_EXPORT_FORMATS_CHARS ||
            !export_formats_valid(o->drive_export_formats)) {
            return FALSE;
        }
        APPEND_OPTION(L"--drive-export-formats %ls ", o->drive_export_formats);
    }
    if (o->version_at[0] != L'\0') {
        if (!version_at_valid(o->version_at) || o->versions) return FALSE;
        APPEND_OPTION(L"--s3-version-at %ls --b2-version-at %ls ", o->version_at, o->version_at);
    }
    if (o->versions) APPEND_OPTION(L"--s3-versions --b2-versions ");
    if (o->versions_deleted) {
        if (!o->versions) return FALSE;
        APPEND_OPTION(L"--s3-version-deleted ");
    }
#undef APPEND_OPTION
    return TRUE;
}

static WCHAR* build_command_line(const WCHAR* exe, const RcloneAccess* access, const WCHAR* args, RcloneResult* result) {
    *result = RCLONE_ERR_OUT_OF_MEMORY;
    WCHAR* config = NULL;
    if (access && has_text(access->config_path)) {
        config = rclone_quote_arg(access->config_path);
        if (!config) return NULL;
    }
    static const WCHAR kGlobal[] = L"--ask-password=false --use-json-log ";
    WCHAR options[RCLONE_EXPORT_FORMATS_CHARS + 512]; /* Every option at once takes some 350 */
    if (!format_options(access ? access->options : NULL, options, _countof(options))) {
        free(config);
        *result = RCLONE_ERR_INVALID_ARG;
        return NULL;
    }
    size_t chars = wcslen(exe) + (config ? wcslen(config) + 10 : 0) + wcslen(kGlobal) + wcslen(options) +
                   wcslen(args) + 4;
    if (chars > MAX_CMDLINE_CHARS) {
        free(config);
        *result = RCLONE_ERR_INVALID_ARG;
        return NULL;
    }
    WCHAR* cmd = (WCHAR*)malloc(chars * sizeof(WCHAR));
    if (cmd) {
        swprintf_s(cmd, chars, L"\"%ls\" %ls%ls%ls%ls%ls", exe, config ? L"--config " : L"", config ? config : L"",
                   config ? L" " : L"", kGlobal, options);
        wcscat_s(cmd, chars, args);
    }
    free(config);
    return cmd;
}

RcloneResult rclone_exec_command(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* args,
    const RcloneExecOptions* options,
    RcloneCommandOutput* out_result
) {
    if (!rclone_exe || !args || !out_result) return RCLONE_ERR_INVALID_ARG;
    memset(out_result, 0, sizeof(RcloneCommandOutput));

    /* Neither a relative name (current directory search) nor a file that is no Windows program */
    if (!exe_startable(rclone_exe, out_result->error_message, _countof(out_result->error_message))) {
        return RCLONE_ERR_SPAWN_FAILED;
    }
    WCHAR folder[CONFIG_MAX_PATH];
    if (!exe_folder(rclone_exe, folder, _countof(folder))) return RCLONE_ERR_INVALID_ARG;

    RcloneResult result = RCLONE_OK;
    WCHAR* cmd_line = build_command_line(rclone_exe, access, args, &result);
    if (!cmd_line) return result;

    size_t env_chars = 0;
    WCHAR* env_block = build_child_environment(access, &env_chars);
    if (!env_block) {
        free(cmd_line);
        return RCLONE_ERR_OUT_OF_MEMORY;
    }

    HANDLE out_pipe = NULL, err_pipe = NULL, job = NULL;
    PROCESS_INFORMATION pi;
    ULONGLONG started = GetTickCount64();
    log_rclone_start(cmd_line, access);
    BOOL spawned = spawn_hidden(cmd_line, env_block, folder, &out_pipe, &err_pipe, &pi, &job);
    DWORD spawn_error = spawned ? 0 : GetLastError();

    /* The password must not outlive the CreateProcess call in this process' memory */
    SecureZeroMemory(env_block, env_chars * sizeof(WCHAR));
    free(env_block);
    free(cmd_line);
    if (!spawned) {
        describe_spawn_failure(rclone_exe, spawn_error, out_result->error_message, _countof(out_result->error_message));
        return RCLONE_ERR_SPAWN_FAILED;
    }
    CloseHandle(pi.hThread);

    ByteBuf out = {0}, err = {0};
    result = RCLONE_ERR_OUT_OF_MEMORY;
    if (bytebuf_append(&out, "", 0) && bytebuf_append(&err, "", 0)) {
        result = collect_output(pi.hProcess, out_pipe, err_pipe, options, &out, &err);
    }

    BOOL exited = FALSE;
    if (result == RCLONE_OK) {
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        exited = TRUE;
        out_result->exit_code = exit_code;
        if (exit_code != 0) {
            build_error_message(&out, &err, out_result->error_message, _countof(out_result->error_message));
            result = classify_failure(exit_code, err.data);
        }
    } else {
        terminate_tree(job, pi.hProcess); /* Timeout, cancellation, unexpected output or memory failure */
    }

    log_rclone_end(result, exited, out_result->exit_code, started, &err);
    CloseHandle(out_pipe);
    CloseHandle(err_pipe);
    CloseHandle(pi.hProcess);
    close_job(job, access, exited);

    out_result->output       = out.data;
    out_result->length       = out.len;
    out_result->error_output = err.data;
    out_result->error_length = err.len;
    return result;
}

void rclone_free_command_output(RcloneCommandOutput* result) {
    if (!result) return;
    free(result->output);
    free(result->error_output);
    memset(result, 0, sizeof(RcloneCommandOutput));
}

/* ------------------------------------------------------------------------------------------ */
/* The commands                                                                               */
/* ------------------------------------------------------------------------------------------ */

/* Runs an rclone command; on failure copies the reason into out_error_msg and frees the output */
static RcloneResult run_and_check(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* args,
    const RcloneExecOptions* options,
    RcloneCommandOutput* cmd_out,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    RcloneResult res = rclone_exec_command(rclone_exe, access, args, options, cmd_out);
    if (res != RCLONE_OK) {
        if (out_error_msg && err_capacity > 0) {
            wcsncpy_s(out_error_msg, err_capacity, cmd_out->error_message, _TRUNCATE);
        }
        rclone_free_command_output(cmd_out);
    }
    return res;
}

RcloneResult rclone_read_version(
    const WCHAR* rclone_exe,
    const RcloneExecOptions* options,
    unsigned* out_version,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !out_version) return RCLONE_ERR_INVALID_ARG;
    *out_version = 0;
    RcloneCommandOutput cmd_out;
    RcloneResult res = run_and_check(rclone_exe, NULL, L"version", options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;

    /* "rclone v1.75.1", also "rclone v1.76.0-beta.9001.abcdef" */
    static const char kPrefix[] = "rclone v";
    unsigned part[3] = {0, 0, 0};
    const char* p = strncmp(cmd_out.output, kPrefix, sizeof(kPrefix) - 1) == 0 ? cmd_out.output + sizeof(kPrefix) - 1
                                                                                : NULL;
    for (int i = 0; p && i < 3; ++i) {
        if (*p < '0' || *p > '9') {
            p = NULL;
            break;
        }
        unsigned long n = 0;
        while (*p >= '0' && *p <= '9' && n < 100000) n = n * 10 + (unsigned long)(*p++ - '0');
        part[i] = (unsigned)n;
        if (i < 2) p = (*p == '.') ? p + 1 : NULL;
    }
    if (p && part[0] < 1000 && part[1] < 1000 && part[2] < 1000 &&
        (*p == '\0' || *p == '\r' || *p == '\n' || *p == '-' || *p == ' ')) {
        *out_version = RCLONE_VERSION(part[0], part[1], part[2]);
    } else {
        res = RCLONE_ERR_JSON_PARSE;
        if (out_error_msg && err_capacity > 0) {
            char* nl = strpbrk(cmd_out.output, "\r\n");
            if (nl) *nl = '\0';
            utf8_to_wide_trunc(cmd_out.output, out_error_msg, err_capacity);
        }
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

/* A growable array of directory entries */
typedef struct {
    WIN32_FIND_DATAW* items;
    size_t count;
    size_t cap;
} FindList;

static BOOL find_list_add(FindList* list, const WIN32_FIND_DATAW* fd) {
    if (list->count >= list->cap) {
        size_t new_cap = list->cap ? list->cap * 2 : 64;
        WIN32_FIND_DATAW* p = (WIN32_FIND_DATAW*)realloc(list->items, new_cap * sizeof(WIN32_FIND_DATAW));
        if (!p) return FALSE;
        list->items = p;
        list->cap   = new_cap;
    }
    list->items[list->count++] = *fd;
    return TRUE;
}

static void set_filetime(FILETIME* ft, uint64_t ticks) {
    ft->dwLowDateTime  = (DWORD)(ticks & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(ticks >> 32);
}

/* One listed item as Total Commander gets it; FALSE when its name does not convert */
static BOOL item_to_find_data(const ListingItem* item, WIN32_FIND_DATAW* fd) {
    memset(fd, 0, sizeof(*fd));
    if (item->name[0] != '\0' &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, item->name, -1, fd->cFileName, MAX_PATH) <= 0) {
        return FALSE;
    }
    fd->dwFileAttributes = FILE_ATTRIBUTE_READONLY | (item->is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
    if (!item->is_dir && item->size != LISTING_SIZE_UNKNOWN) {
        fd->nFileSizeHigh = (DWORD)(item->size >> 32);
        fd->nFileSizeLow  = (DWORD)(item->size & 0xFFFFFFFFULL);
    }
    if (item->mtime != LISTING_TIME_UNKNOWN) {
        set_filetime(&fd->ftLastWriteTime, item->mtime);
        fd->ftCreationTime   = fd->ftLastWriteTime;
        fd->ftLastAccessTime = fd->ftLastWriteTime;
    } else {
        FS_SET_TIME_UNKNOWN(fd->ftLastWriteTime);
    }
    return TRUE;
}

static void add_remote(void* ctx, const char* name, const char* type) {
    (void)type;
    FindList* list = (FindList*)ctx;
    WIN32_FIND_DATAW fd;
    memset(&fd, 0, sizeof(fd));
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, fd.cFileName, MAX_PATH) <= 0) return;
    fd.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY;
    FS_SET_TIME_UNKNOWN(fd.ftLastWriteTime);
    if (!find_list_add(list, &fd)) list->cap = SIZE_MAX; /* Marks the failure for the caller */
}

RcloneResult rclone_list_remotes(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_items || !out_count) return RCLONE_ERR_INVALID_ARG;
    *out_items = NULL;
    *out_count = 0;
    RcloneCommandOutput cmd_out;
    RcloneResult res = run_and_check(rclone_exe, access, L"listremotes --json", options, &cmd_out, out_error_msg,
                                     err_capacity);
    if (res != RCLONE_OK) return res;
    FindList list = {0};
    if (!listing_parse_remotes(cmd_out.output, cmd_out.length, add_remote, &list)) {
        res = RCLONE_ERR_JSON_PARSE;
    } else if (list.cap == SIZE_MAX) {
        res = RCLONE_ERR_OUT_OF_MEMORY;
    }
    rclone_free_command_output(&cmd_out);
    if (res != RCLONE_OK) {
        free(list.items);
        return res;
    }
    *out_items = list.items;
    *out_count = list.count;
    return RCLONE_OK;
}

/* The quoted argument "<remote>:<path>" after "--", on the heap; NULL with `*result` set */
static WCHAR* remote_argument(const WCHAR* remote, const WCHAR* subpath, RcloneResult* result) {
    WCHAR path[MAX_REMOTE_PATH];
    if (!rclone_remote_path(remote, subpath, path, _countof(path))) {
        *result = RCLONE_ERR_INVALID_ARG;
        return NULL;
    }
    WCHAR* quoted = rclone_quote_arg(path);
    if (!quoted) *result = RCLONE_ERR_OUT_OF_MEMORY;
    return quoted;
}

/* The last component of `subpath` in UTF-8, "" for none or one too long */
static void last_component_utf8(const WCHAR* subpath, char* out, size_t cap) {
    size_t len = wcslen(subpath);
    while (len > 0 && subpath[len - 1] == L'\\') len--;
    size_t start = len;
    while (start > 0 && subpath[start - 1] != L'\\') start--;
    int n = len > start ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, subpath + start, (int)(len - start), out,
                                              (int)cap - 1, NULL, NULL)
                        : 0;
    out[n > 0 ? n : 0] = '\0';
}

/*
 * The arguments of `lsjson` listing the folder `subpath` of `remote`, on the heap; NULL with
 * `*result` set. `recursive`: everything below it.
 *
 * `beside_file`: the folder has a file of its name beside it (S3 allows both), which rclone lists
 * when given that path. So the folder above is listed, of it only what is in this one: -R
 * --max-depth 2 --include with the pattern of all below "/<name>/". The paths then start with
 * "<name>/", and the folder itself is listed too.
 */
static WCHAR* lsjson_arguments(const RcloneAccess* access, const WCHAR* remote, const WCHAR* subpath, BOOL recursive,
                               BOOL beside_file, RcloneResult* result) {
    size_t len = wcslen(subpath), cap = MAX_REMOTE_PATH * 4 + 128;
    WCHAR* folder  = _wcsdup(subpath);
    WCHAR* pattern = (WCHAR*)malloc((len * 2 + 8) * sizeof(WCHAR));
    WCHAR* args    = (WCHAR*)malloc(cap * sizeof(WCHAR));
    WCHAR *target = NULL, *include = NULL;
    BOOL ok = FALSE;
    *result = RCLONE_ERR_OUT_OF_MEMORY;
    if (!folder || !pattern || !args) goto done;
    if (beside_file) {
        while (len > 0 && folder[len - 1] == L'\\') len--;
        size_t start = len, o = 0;
        while (start > 0 && folder[start - 1] != L'\\') start--;
        if (start == len) {
            *result = RCLONE_ERR_INVALID_ARG;
            goto done;
        }
        pattern[o++] = L'/';
        for (size_t i = start; i < len; ++i) { /* The name as it is: rclone's patterns escape with '\' */
            if (wcschr(L"*?[]{}", folder[i])) pattern[o++] = L'\\';
            pattern[o++] = folder[i];
        }
        wmemcpy(pattern + o, L"/**", 4);
        folder[start] = L'\0';
        include       = rclone_quote_arg(pattern);
        if (!include) goto done;
    }
    target = remote_argument(remote, folder, result);
    if (!target) goto done;
    ok = _snwprintf_s(args, cap, _TRUNCATE, L"lsjson %ls%ls%ls--no-mimetype %ls%ls%ls-- %ls",
                      recursive || beside_file ? L"-R " : L"", beside_file && !recursive ? L"--max-depth 2 " : L"",
                      no_modtime_arg(access), include ? L"--include " : L"", include ? include : L"",
                      include ? L" " : L"", target) > 0;
    *result = ok ? RCLONE_OK : RCLONE_ERR_INVALID_ARG;
done:
    free(folder);
    free(pattern);
    free(include);
    free(target);
    if (!ok) {
        free(args);
        args = NULL;
    }
    return args;
}

typedef struct {
    ListingStream stream;
    FindList list;
    BOOL beside_file; /* Listed from the folder above (lsjson_arguments) */
} ListFolderState;

static RcloneResult list_folder_line(const char* line, size_t len, void* ctx) {
    ListFolderState* st = (ListFolderState*)ctx;
    ListingItem item;
    ListingStatus s = listing_stream_line(&st->stream, line, len, &item);
    if (s == LISTING_BAD_JSON) return RCLONE_ERR_JSON_PARSE;
    if (s == LISTING_SKIP || (st->beside_file && !item.nested)) return RCLONE_OK;
    WIN32_FIND_DATAW fd;
    if (!item_to_find_data(&item, &fd)) return RCLONE_OK;
    if (st->list.count >= RCLONE_MAX_FOLDER_ENTRIES) return RCLONE_ERR_TOO_MANY;
    return find_list_add(&st->list, &fd) ? RCLONE_OK : RCLONE_ERR_OUT_OF_MEMORY;
}

static RcloneResult list_folder(const WCHAR* rclone_exe, const RcloneAccess* access, const WCHAR* remote,
                                const WCHAR* subpath, BOOL beside_file, const RcloneExecOptions* options,
                                WIN32_FIND_DATAW** out_items, size_t* out_count, WCHAR* out_error_msg,
                                size_t err_capacity) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !subpath || !out_items || !out_count) return RCLONE_ERR_INVALID_ARG;
    *out_items = NULL;
    *out_count = 0;
    RcloneResult res = RCLONE_OK;
    WCHAR* args      = lsjson_arguments(access, remote, subpath, FALSE, beside_file, &res);
    if (!args) return res;

    ListFolderState st;
    memset(&st, 0, sizeof(st));
    listing_stream_init(&st.stream);
    st.beside_file = beside_file;
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    if (options) opts = *options;
    opts.line_proc = list_folder_line;
    opts.line_ctx  = &st;
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, &opts, &cmd_out, out_error_msg, err_capacity);
    free(args);
    if (res == RCLONE_OK) {
        rclone_free_command_output(&cmd_out);
        if (!listing_stream_complete(&st.stream)) res = RCLONE_ERR_JSON_PARSE;
    }
    if (res == RCLONE_ERR_TOO_MANY && out_error_msg && err_capacity > 0) {
        _snwprintf_s(out_error_msg, err_capacity, _TRUNCATE,
                     L"The folder has more than %u entries, more than the plugin lists.",
                     (unsigned)RCLONE_MAX_FOLDER_ENTRIES);
    }
    if (res != RCLONE_OK) {
        free(st.list.items);
        return res;
    }
    *out_items = st.list.items;
    *out_count = st.list.count;
    return RCLONE_OK;
}

RcloneResult rclone_list_folder(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    return list_folder(rclone_exe, access, remote, subpath, FALSE, options, out_items, out_count, out_error_msg,
                       err_capacity);
}

RcloneResult rclone_list_folder_beside_file(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    return list_folder(rclone_exe, access, remote, subpath, TRUE, options, out_items, out_count, out_error_msg,
                       err_capacity);
}

typedef struct {
    ListingStream stream;
    const char* file; /* UTF-8; NULL: every entry of the folder */
    RcloneVersion* items;
    size_t count, cap;
    BOOL beside_file; /* Listed from the folder above (lsjson_arguments) */
    size_t seen;      /* Entries listed */
    char self[LISTING_NAME_BYTES]; /* The name of the folder */
    BOOL self_seen;   /* The first entry is a file of that name */
} ListVersionsState;

static RcloneResult list_versions_line(const char* line, size_t len, void* ctx) {
    ListVersionsState* st = (ListVersionsState*)ctx;
    ListingItem item;
    ListingStatus s = listing_stream_line(&st->stream, line, len, &item);
    if (s == LISTING_BAD_JSON) return RCLONE_ERR_JSON_PARSE;
    if (s == LISTING_SKIP || (st->beside_file && !item.nested)) return RCLONE_OK;
    if (st->seen++ == 0) st->self_seen = !item.is_dir && strcmp(item.name, st->self) == 0;
    if (item.is_dir && st->file) return RCLONE_OK;
    uint64_t ticks = 0;
    char base[LISTING_NAME_BYTES];
    if (st->file) {
        if (listing_version_of(item.name, st->file, &ticks) == LISTING_VERSION_NONE) return RCLONE_OK;
        strcpy_s(base, sizeof(base), st->file);
    } else if (item.is_dir) {
        strcpy_s(base, sizeof(base), item.name);
    } else if (listing_version_split(item.name, base, sizeof(base), &ticks) == LISTING_VERSION_NONE ||
               !listing_name_usable(base, strlen(base))) {
        return RCLONE_OK;
    }
    RcloneVersion v;
    memset(&v, 0, sizeof(v));
    if (!item_to_find_data(&item, &v.find)) return RCLONE_OK;
    utf8_to_wide_trunc(base, v.find.cFileName, MAX_PATH);
    v.ticks = ticks;
    if (st->count >= RCLONE_MAX_FOLDER_ENTRIES) return RCLONE_ERR_TOO_MANY;
    if (st->count >= st->cap) {
        size_t new_cap   = st->cap ? st->cap * 2 : 16;
        RcloneVersion* p = (RcloneVersion*)realloc(st->items, new_cap * sizeof(RcloneVersion));
        if (!p) return RCLONE_ERR_OUT_OF_MEMORY;
        st->items = p;
        st->cap   = new_cap;
    }
    st->items[st->count++] = v;
    return RCLONE_OK;
}

/* One `lsjson` of `folder` with versions (and deletion markers when `deleted`) into `st` */
static RcloneResult run_versions_listing(const WCHAR* rclone_exe, const RcloneAccess* access, const WCHAR* remote,
                                         const WCHAR* folder, BOOL deleted, const RcloneExecOptions* options,
                                         ListVersionsState* st,
                                         WCHAR* out_error_msg, size_t err_capacity) {
    /* The run's options, listing versions instead of as of a time, with the server's times */
    RcloneOptions run_options;
    memset(&run_options, 0, sizeof(run_options));
    run_options.low_level_retries = -1;
    if (access->options) run_options = *access->options;
    run_options.version_at[0]    = L'\0';
    run_options.versions         = TRUE;
    run_options.versions_deleted = deleted;
    run_options.server_modtime   = TRUE;
    RcloneAccess run_access      = *access;
    run_access.options           = &run_options;

    RcloneResult res = RCLONE_OK;
    WCHAR* args      = lsjson_arguments(&run_access, remote, folder, FALSE, st->beside_file, &res);
    if (!args) return res;
    listing_stream_init(&st->stream);
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    if (options) opts = *options;
    opts.line_proc = list_versions_line;
    opts.line_ctx  = st;
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, &run_access, args, &opts, &cmd_out, out_error_msg, err_capacity);
    free(args);
    if (res == RCLONE_OK) {
        rclone_free_command_output(&cmd_out);
        if (!listing_stream_complete(&st->stream)) res = RCLONE_ERR_JSON_PARSE;
    }
    return res;
}

/* Orders versions by name, then time (deletion markers found by bsearch) */
static int compare_versions(const void* a, const void* b) {
    const RcloneVersion* x = (const RcloneVersion*)a;
    const RcloneVersion* y = (const RcloneVersion*)b;
    int c = wcscmp(x->find.cFileName, y->find.cFileName);
    if (c != 0) return c;
    return x->ticks < y->ticks ? -1 : x->ticks > y->ticks ? 1 : 0;
}

/*
 * Appends to `st` the deletion markers of `with_markers`, the same listing with
 * --s3-version-deleted: its earlier versions of size 0 that `st` does not have
 */
static RcloneResult add_deletion_markers(ListVersionsState* st, const ListVersionsState* with_markers) {
    RcloneVersion* sorted = NULL;
    if (st->count > 0) {
        sorted = (RcloneVersion*)malloc(st->count * sizeof(RcloneVersion));
        if (!sorted) return RCLONE_ERR_OUT_OF_MEMORY;
        memcpy(sorted, st->items, st->count * sizeof(RcloneVersion));
        qsort(sorted, st->count, sizeof(RcloneVersion), compare_versions);
    }
    size_t known = st->count;
    RcloneResult res = RCLONE_OK;
    for (size_t i = 0; res == RCLONE_OK && i < with_markers->count; ++i) {
        const RcloneVersion* m = &with_markers->items[i];
        if (m->ticks == 0 || (m->find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || m->find.nFileSizeLow != 0 ||
            m->find.nFileSizeHigh != 0 ||
            (known > 0 && bsearch(m, sorted, known, sizeof(RcloneVersion), compare_versions))) {
            continue;
        }
        if (st->count >= RCLONE_MAX_FOLDER_ENTRIES) {
            res = RCLONE_ERR_TOO_MANY;
        } else if (st->count >= st->cap) {
            size_t new_cap   = st->cap ? st->cap * 2 : 16;
            RcloneVersion* p = (RcloneVersion*)realloc(st->items, new_cap * sizeof(RcloneVersion));
            if (!p) {
                res = RCLONE_ERR_OUT_OF_MEMORY;
                break;
            }
            st->items = p;
            st->cap   = new_cap;
        }
        if (res == RCLONE_OK) {
            st->items[st->count] = *m;
            st->items[st->count++].deleted = TRUE;
        }
    }
    free(sorted);
    return res;
}

/* A folder of the listing, sorted by name (rclone_folders_holding) */
typedef struct {
    const WCHAR* name;
    size_t index;
} FolderName;

typedef struct {
    ListingStream stream;
    ListingEntry entry;
    char latest[LISTING_PATH_BYTES]; /* listing_entry_deleted() */
    char last[LISTING_NAME_BYTES];   /* The folder found last: rclone lists what is in one together */
    const FolderName* folders;
    size_t count, missing;
    BOOL* holds;
    RcloneHolds what;
    char self[LISTING_NAME_BYTES]; /* The name of the folder */
    BOOL beside_file;              /* Listed from the folder above (lsjson_arguments) */
    size_t seen;
    BOOL self_seen; /* The first entry is a file of that name */
} HoldingState;

static int compare_folder_names(const void* a, const void* b) {
    return wcscmp(((const FolderName*)a)->name, ((const FolderName*)b)->name);
}

static RcloneResult holding_line(const char* line, size_t len, void* ctx) {
    HoldingState* st = (HoldingState*)ctx;
    ListingStatus s  = listing_stream_entry(&st->stream, line, len, &st->entry);
    if (s == LISTING_BAD_JSON) return RCLONE_ERR_JSON_PARSE;
    if (s == LISTING_SKIP || (st->beside_file && !listing_entry_below(&st->entry, st->self))) return RCLONE_OK;
    const ListingEntry* e = &st->entry;
    if (st->seen++ == 0) st->self_seen = !e->is_dir && !e->nested && strcmp(e->first, st->self) == 0;
    /*
     * Something in a folder; as of a time also the folder itself (an object "<folder>/"), except
     * with --include, where rclone lists every folder there ever was
     */
    BOOL counts = st->what == RCLONE_HOLDS_DELETED   ? listing_entry_deleted(e, st->latest) && e->nested
                  : st->what == RCLONE_HOLDS_EARLIER ? e->nested && listing_entry_earlier(e)
                                                     : e->nested || (e->is_dir && !st->beside_file);
    if (!counts || e->first[0] == '\0' || strcmp(e->first, st->last) == 0) return RCLONE_OK;
    memcpy(st->last, e->first, strlen(e->first) + 1);
    WCHAR name[MAX_PATH];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e->first, -1, name, MAX_PATH) <= 0) return RCLONE_OK;
    FolderName key          = {name, 0};
    const FolderName* found = (const FolderName*)bsearch(&key, st->folders, st->count, sizeof(key), compare_folder_names);
    if (found && !st->holds[found->index]) {
        st->holds[found->index] = TRUE;
        st->missing--;
    }
    return st->missing == 0 ? RCLONE_ERR_CANCELLED : RCLONE_OK; /* Nothing left to look for: rclone is ended */
}

RcloneResult rclone_folders_holding(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    RcloneHolds what,
    const RcloneExecOptions* options,
    const WIN32_FIND_DATAW* items,
    size_t count,
    BOOL* holds,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || (count > 0 && (!items || !holds))) return RCLONE_ERR_INVALID_ARG;
    size_t folder_count = 0;
    for (size_t i = 0; i < count; ++i) {
        holds[i] = FALSE;
        if ((items[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) folder_count++;
    }
    if (folder_count == 0) return RCLONE_OK;
    RcloneResult res    = RCLONE_OK;
    FolderName* folders = (FolderName*)malloc(folder_count * sizeof(FolderName));
    HoldingState* st    = (HoldingState*)calloc(1, sizeof(HoldingState));
    if (!folders || !st) {
        free(folders);
        free(st);
        return RCLONE_ERR_OUT_OF_MEMORY;
    }
    size_t n = 0;
    for (size_t i = 0; i < count && n < folder_count; ++i) {
        if ((items[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        folders[n].name    = items[i].cFileName;
        folders[n++].index = i;
    }
    qsort(folders, n, sizeof(FolderName), compare_folder_names);

    /* The run's options; without times, which on S3 can take a request per file */
    RcloneOptions run_options;
    memset(&run_options, 0, sizeof(run_options));
    run_options.low_level_retries = -1;
    if (access->options) run_options = *access->options;
    run_options.no_modtime = TRUE;
    if (what != RCLONE_HOLDS_ANYTHING) {
        run_options.version_at[0] = L'\0';
        run_options.versions      = TRUE;
    }
    RcloneAccess run_access = *access;
    run_access.options      = &run_options;
    last_component_utf8(subpath, st->self, sizeof(st->self));
    st->folders = folders;
    st->count = st->missing = n;
    st->holds   = holds;
    st->what    = what;
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    if (options) opts = *options;
    opts.line_proc = holding_line;
    opts.line_ctx  = st;
    for (int run = 0; run < 2; ++run) {
        WCHAR* args = lsjson_arguments(&run_access, remote, subpath, TRUE, st->beside_file, &res);
        if (!args) break;
        listing_stream_init(&st->stream);
        RcloneCommandOutput cmd_out;
        res = run_and_check(rclone_exe, &run_access, args, &opts, &cmd_out, out_error_msg, err_capacity);
        free(args);
        if (res == RCLONE_OK) {
            rclone_free_command_output(&cmd_out);
            if (!listing_stream_complete(&st->stream)) res = RCLONE_ERR_JSON_PARSE;
        }
        if (res != RCLONE_OK || st->seen != 1 || !st->self_seen) break;
        /*
         * The file beside the folder was listed. With --include rclone sorts by name, a version often
         * before its latest: a folder may then be taken to hold deleted files when it holds none.
         */
        st->beside_file = TRUE;
    }
    if (st->missing == 0) res = RCLONE_OK;
    free(folders);
    free(st);
    return res;
}

RcloneResult rclone_list_versions(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* folder,
    const WCHAR* file_name,
    BOOL with_deleted,
    const RcloneExecOptions* options,
    RcloneVersion** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_items || !out_count) return RCLONE_ERR_INVALID_ARG;
    *out_items = NULL;
    *out_count = 0;
    char file[LISTING_NAME_BYTES];
    if (file_name &&
        (file_name[0] == L'\0' || wcschr(file_name, L'\\') ||
         WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, file_name, -1, file, (int)sizeof(file), NULL, NULL) <= 0)) {
        return RCLONE_ERR_INVALID_ARG;
    }
    ListVersionsState st, markers;
    memset(&st, 0, sizeof(st));
    memset(&markers, 0, sizeof(markers));
    st.file      = file_name ? file : NULL;
    markers.file = st.file;
    last_component_utf8(folder, st.self, sizeof(st.self));
    RcloneResult res = run_versions_listing(rclone_exe, access, remote, folder, FALSE, options, &st, out_error_msg,
                                            err_capacity);
    if (res == RCLONE_OK && st.seen == 1 && st.self_seen) { /* Perhaps the file beside the folder */
        ListVersionsState below;
        memset(&below, 0, sizeof(below));
        below.file        = st.file;
        below.beside_file = TRUE;
        res = run_versions_listing(rclone_exe, access, remote, folder, FALSE, options, &below, out_error_msg,
                                   err_capacity);
        if (res == RCLONE_OK && below.seen > 0) {
            free(st.items);
            st                  = below;
            markers.beside_file = TRUE;
        } else {
            free(below.items);
        }
    }
    if (res == RCLONE_OK && with_deleted) {
        res = run_versions_listing(rclone_exe, access, remote, folder, TRUE, options, &markers, out_error_msg,
                                   err_capacity);
        if (res == RCLONE_OK) res = add_deletion_markers(&st, &markers);
    }
    free(markers.items);
    if (res == RCLONE_ERR_TOO_MANY && out_error_msg && err_capacity > 0) {
        _snwprintf_s(out_error_msg, err_capacity, _TRUNCATE, L"More than %u versions, more than the plugin lists.",
                     (unsigned)RCLONE_MAX_FOLDER_ENTRIES);
    }
    if (res != RCLONE_OK) {
        free(st.items);
        return res;
    }
    *out_items = st.items;
    *out_count = st.count;
    return RCLONE_OK;
}

RcloneResult rclone_stat(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW* out_item,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_item) return RCLONE_ERR_INVALID_ARG;
    memset(out_item, 0, sizeof(*out_item));
    RcloneResult res = RCLONE_OK;
    WCHAR* target = remote_argument(remote, subpath, &res);
    if (!target) return res;
    WCHAR args[MAX_REMOTE_PATH * 2 + 64];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"lsjson --stat %ls--no-mimetype -- %ls", no_modtime_arg(access),
                 target);
    free(target);

    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    ListingItem item;
    ListingStatus s = listing_parse_item(cmd_out.output, cmd_out.length, &item);
    rclone_free_command_output(&cmd_out);
    if (s == LISTING_SKIP) {
        /* The remote's root has an empty name, which a listing never has: a folder */
        memset(&item, 0, sizeof(item));
        item.is_dir = 1;
        item.size   = LISTING_SIZE_UNKNOWN;
    } else if (s != LISTING_OK) {
        return RCLONE_ERR_JSON_PARSE;
    }
    return item_to_find_data(&item, out_item) ? RCLONE_OK : RCLONE_ERR_JSON_PARSE;
}

/* The output of one command, read whole: what `size`, `about` and `lsjson --stat` print is small */
#define SMALL_OUTPUT_MAX (256u * 1024u)

RcloneResult rclone_stat_details(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    BOOL hashes,
    const RcloneExecOptions* options,
    char* out_text,
    size_t text_capacity,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_text || text_capacity == 0) return RCLONE_ERR_INVALID_ARG;
    out_text[0]      = '\0';
    RcloneResult res = RCLONE_OK;
    WCHAR* target    = remote_argument(remote, subpath, &res);
    if (!target) return res;
    WCHAR args[MAX_REMOTE_PATH * 2 + 64];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"lsjson --stat --metadata %ls%ls-- %ls", hashes ? L"--hash " : L"",
                 no_modtime_arg(access), target);
    free(target);
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    if (cmd_out.length > SMALL_OUTPUT_MAX ||
        !listing_format_details(cmd_out.output, cmd_out.length, out_text, text_capacity)) {
        res = RCLONE_ERR_JSON_PARSE;
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

RcloneResult rclone_size(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    RcloneSize* out_size,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_size) return RCLONE_ERR_INVALID_ARG;
    memset(out_size, 0, sizeof(*out_size));
    RcloneResult res = RCLONE_OK;
    WCHAR* target    = remote_argument(remote, subpath, &res);
    if (!target) return res;
    WCHAR args[MAX_REMOTE_PATH * 2 + 64];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"size --json -- %ls", target);
    free(target);
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    if (cmd_out.length > SMALL_OUTPUT_MAX ||
        !listing_parse_size(cmd_out.output, cmd_out.length, &out_size->count, &out_size->bytes, &out_size->sizeless)) {
        res = RCLONE_ERR_JSON_PARSE;
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

RcloneResult rclone_about(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const RcloneExecOptions* options,
    ListingAbout* out_about,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out_about) return RCLONE_ERR_INVALID_ARG;
    listing_parse_about("", 0, out_about); /* Everything unknown */
    RcloneResult res = RCLONE_OK;
    WCHAR* target    = remote_argument(remote, L"", &res);
    if (!target) return res;
    WCHAR args[MAX_REMOTE_PATH + 64];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"about --json -- %ls", target);
    free(target);
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    if (cmd_out.length > SMALL_OUTPUT_MAX || !listing_parse_about(cmd_out.output, cmd_out.length, out_about)) {
        res = RCLONE_ERR_JSON_PARSE;
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

/* ------------------------------------------------------------------------------------------ */
/* Copying a file                                                                             */
/* ------------------------------------------------------------------------------------------ */

#define COPY_CHUNK_BYTES (64u * 1024u)

/* State of one streaming copy: data goes to a temporary file that replaces the target on success */
typedef struct {
    const WCHAR* final_path;
    WCHAR* part_path;        /* Heap: <target dir>\~rc<thread id>[-<n>].tmp (short, to stay below MAX_PATH) */
    BOOL overwrite;
    HANDLE hLocal;           /* Handle of the temporary file (INVALID_HANDLE_VALUE until the first byte) */
    BOOL part_created;       /* TRUE while the temporary file exists on disk and must be cleaned up */
    ULONGLONG written;       /* Cumulative payload bytes written */
    ULONGLONG last_poll;     /* Tick of the last progress/cancel callback */
    ULONGLONG last_activity; /* Tick of the last byte received from rclone (inactivity timeout) */
    BOOL first_reported;     /* TRUE once the first payload chunk was reported to the progress callback */
    RcloneCopyProgressProc progress_proc;
    void* progress_ctx;
    char* chunk;
} CopyState;

static BOOL is_unknown_time(const FILETIME* ft) {
    return ft->dwHighDateTime == 0xFFFFFFFF && ft->dwLowDateTime == 0xFFFFFFFE;
}

#define PARTIAL_NAME_CHARS 32 /* "~rc" + thread id + "-" + attempt + ".tmp" + NUL, rounded up */
#define PARTIAL_ATTEMPTS   100

/* Length of the directory part of path, including its trailing separator */
static size_t dir_part_length(const WCHAR* path) {
    size_t dir_len = 0;
    for (size_t i = 0; path[i] != L'\0'; ++i) {
        if (path[i] == L'\\' || path[i] == L'/') dir_len = i + 1;
    }
    return dir_len;
}

/* Writes the name of temporary file `attempt` ("~rc<tid>.tmp", then "~rc<tid>-<n>.tmp") into part */
static void set_partial_name(WCHAR* part, size_t dir_len, unsigned attempt) {
    if (attempt == 0) {
        swprintf_s(part + dir_len, PARTIAL_NAME_CHARS, L"~rc%lx.tmp", GetCurrentThreadId());
    } else {
        swprintf_s(part + dir_len, PARTIAL_NAME_CHARS, L"~rc%lx-%x.tmp", GetCurrentThreadId(), attempt);
    }
}

/* Builds "<dir of final_path>\~rc<tid>.tmp" on the heap. Returns NULL on failure. */
static WCHAR* make_partial_path(const WCHAR* final_path) {
    size_t dir_len = dir_part_length(final_path);
    WCHAR* part    = (WCHAR*)malloc((dir_len + PARTIAL_NAME_CHARS) * sizeof(WCHAR));
    if (!part) return NULL;
    wmemcpy(part, final_path, dir_len);
    set_partial_name(part, dir_len, 0);
    return part;
}

/*
 * Returns the open temporary file, creating it on first use. INVALID_HANDLE_VALUE on failure.
 * CREATE_NEW never truncates or follows anything already there (a user's file of that name, or a
 * link planted in a shared target folder); the next name is tried instead.
 */
static HANDLE copy_get_partial(CopyState* st) {
    if (st->hLocal != INVALID_HANDLE_VALUE) return st->hLocal;
    size_t dir_len = dir_part_length(st->final_path);
    HANDLE h       = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < PARTIAL_ATTEMPTS; ++attempt) {
        set_partial_name(st->part_path, dir_len, attempt);
        h = CreateFileW(st->part_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                        NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err != ERROR_FILE_EXISTS && err != ERROR_ALREADY_EXISTS) break;
    }
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    st->hLocal       = h;
    st->part_created = TRUE;
    return h;
}

/*
 * Moves every byte available on rclone's stdout into the temporary file (opened lazily on the first
 * byte). The progress callback runs at most every CANCEL_POLL_MS so multi-GB transfers do not flood
 * Total Commander with UI updates.
 */
static RcloneResult copy_drain_stdout(HANDLE out_pipe, CopyState* st, BOOL* out_eof) {
    while (!*out_eof) {
        DWORD avail = 0, got = 0;
        if (!PeekNamedPipe(out_pipe, NULL, 0, NULL, &avail, NULL)) {
            *out_eof = TRUE;
            break;
        }
        if (avail == 0) break;
        if (!ReadFile(out_pipe, st->chunk, avail < COPY_CHUNK_BYTES ? avail : COPY_CHUNK_BYTES, &got, NULL) ||
            got == 0) {
            *out_eof = TRUE;
            break;
        }
        ULONGLONG now     = GetTickCount64();
        st->last_activity = now;
        HANDLE hf = copy_get_partial(st);
        if (hf == INVALID_HANDLE_VALUE) return RCLONE_ERR_LOCAL_WRITE;
        DWORD written = 0;
        if (!WriteFile(hf, st->chunk, got, &written, NULL) || written != got) return RCLONE_ERR_LOCAL_WRITE;
        st->written += written;
        if (st->progress_proc && (!st->first_reported || now - st->last_poll >= CANCEL_POLL_MS)) {
            st->first_reported = TRUE;
            st->last_poll      = now;
            if (st->progress_proc(st->written, st->progress_ctx)) return RCLONE_ERR_CANCELLED;
        }
    }
    return RCLONE_OK;
}

/* Finalizes a successful transfer: applies the mtime and moves the temporary file over the target */
static RcloneResult copy_commit(CopyState* st, const FILETIME* mtime) {
    HANDLE hf = copy_get_partial(st); /* Zero-byte file: nothing was streamed, create it now */
    if (hf == INVALID_HANDLE_VALUE) return RCLONE_ERR_LOCAL_WRITE;
    if (mtime != NULL && !is_unknown_time(mtime)) SetFileTime(hf, NULL, NULL, mtime);
    CloseHandle(hf);
    st->hLocal = INVALID_HANDLE_VALUE;

    DWORD flags          = 0;
    DWORD read_only_attr = 0; /* Attributes of a read-only target, restored if it cannot be replaced */
    if (st->overwrite) {
        DWORD attr = GetFileAttributesW(st->final_path);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY) != 0 &&
            (attr & FILE_ATTRIBUTE_DIRECTORY) == 0 && SetFileAttributesW(st->final_path, attr & ~FILE_ATTRIBUTE_READONLY)) {
            read_only_attr = attr;
        }
        flags = MOVEFILE_REPLACE_EXISTING;
    }
    if (!MoveFileExW(st->part_path, st->final_path, flags)) {
        if (read_only_attr != 0) SetFileAttributesW(st->final_path, read_only_attr);
        return RCLONE_ERR_LOCAL_WRITE;
    }
    st->part_created = FALSE;
    return RCLONE_OK;
}

RcloneResult rclone_write_local_file(
    const WCHAR* local_dest_path,
    const void* data,
    size_t len,
    BOOL overwrite,
    const FILETIME* mtime
) {
    if (!local_dest_path || local_dest_path[0] == L'\0' || (!data && len > 0)) return RCLONE_ERR_INVALID_ARG;
    if (!overwrite && GetFileAttributesW(local_dest_path) != INVALID_FILE_ATTRIBUTES) return RCLONE_ERR_LOCAL_WRITE;
    CopyState st;
    memset(&st, 0, sizeof(st));
    st.final_path = local_dest_path;
    st.overwrite  = overwrite;
    st.hLocal     = INVALID_HANDLE_VALUE;
    st.part_path  = make_partial_path(local_dest_path);
    if (!st.part_path) return RCLONE_ERR_OUT_OF_MEMORY;
    HANDLE hf    = copy_get_partial(&st);
    BOOL written = hf != INVALID_HANDLE_VALUE;
    for (size_t done = 0; written && done < len;) {
        DWORD part = len - done > COPY_CHUNK_BYTES ? COPY_CHUNK_BYTES : (DWORD)(len - done), got = 0;
        written    = WriteFile(hf, (const char*)data + done, part, &got, NULL) && got == part;
        done += got;
    }
    RcloneResult result = written ? copy_commit(&st, mtime) : RCLONE_ERR_LOCAL_WRITE;
    if (st.hLocal != INVALID_HANDLE_VALUE) CloseHandle(st.hLocal);
    if (st.part_created) DeleteFileW(st.part_path);
    free(st.part_path);
    return result;
}

/* Copies a word of rclone's output (spaces and quotes around it dropped) if it is `allowed` characters only */
static BOOL copy_word(const char* text, size_t len, BOOL (*allowed)(char c), WCHAR* out) {
    while (len > 0 && (text[0] == ' ' || text[0] == '"' || text[0] == '\t' || text[0] == '\r' || text[0] == '\n')) {
        text++;
        len--;
    }
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '"' || text[len - 1] == '\t' || text[len - 1] == '\r' ||
                       text[len - 1] == '\n')) {
        len--;
    }
    if (len == 0 || len >= RCLONE_WORD_CHARS) return FALSE;
    for (size_t i = 0; i < len; ++i) {
        if (!allowed(text[i])) return FALSE;
        out[i] = (WCHAR)(unsigned char)text[i];
    }
    out[len] = L'\0';
    return TRUE;
}

static BOOL is_type_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static BOOL is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

typedef struct {
    const char* name;
    WCHAR* type;
    BOOL found, valid;
} RemoteTypeSearch;

static void find_remote_type(void* ctx, const char* name, const char* type) {
    RemoteTypeSearch* s = (RemoteTypeSearch*)ctx;
    if (s->found || strcmp(name, s->name) != 0) return;
    s->found = TRUE;
    s->valid = copy_word(type, strlen(type), is_type_char, s->type);
}

RcloneResult rclone_remote_type(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    WCHAR* out_type,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !remote || !out_type) return RCLONE_ERR_INVALID_ARG;
    out_type[0] = L'\0';
    char name[LISTING_NAME_BYTES];
    size_t name_len = 0;
    if (!component_utf8(remote, wcslen(remote), name, sizeof(name), &name_len) ||
        !listing_remote_name_valid(name, name_len)) {
        return RCLONE_ERR_INVALID_ARG;
    }
    RcloneCommandOutput cmd_out;
    RcloneResult res = run_and_check(rclone_exe, access, L"listremotes --json", options, &cmd_out, out_error_msg,
                                     err_capacity);
    if (res != RCLONE_OK) return res;
    RemoteTypeSearch search = {name, out_type, FALSE, FALSE};
    if (!listing_parse_remotes(cmd_out.output, cmd_out.length, find_remote_type, &search)) {
        res = RCLONE_ERR_JSON_PARSE;
    } else if (!search.found) {
        res = RCLONE_ERR_PATH_NOT_FOUND;
        if (out_error_msg && err_capacity > 0) {
            _snwprintf_s(out_error_msg, err_capacity, _TRUNCATE, L"The configuration file has no remote '%ls'.", remote);
        }
    } else if (!search.valid) {
        out_type[0] = L'\0';
        res         = RCLONE_ERR_JSON_PARSE;
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

RcloneResult rclone_alias_target(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    WCHAR* out_name,
    WCHAR* out_type,
    WCHAR* out_bucket,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !remote || !out_name || !out_type || !out_bucket) return RCLONE_ERR_INVALID_ARG;
    out_name[0] = out_type[0] = out_bucket[0] = L'\0';
    RcloneResult res = RCLONE_OK;
    WCHAR* target    = remote_argument(remote, L"", &res);
    if (!target) return res;
    WCHAR args[MAX_PATH * 2 + 64];
    int n = _snwprintf_s(args, _countof(args), _TRUNCATE, L"backend features -- %ls", target);
    free(target);
    if (n < 0) return RCLONE_ERR_INVALID_ARG;
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, access, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    char name[LISTING_NAME_BYTES], bucket[LISTING_NAME_BYTES];
    BOOL ok = listing_parse_features(cmd_out.output, cmd_out.length, name, sizeof(name), bucket, sizeof(bucket));
    rclone_free_command_output(&cmd_out);
    if (ok && bucket[0] != '\0' &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bucket, -1, out_bucket, MAX_PATH) <= 0) {
        out_bucket[0] = L'\0';
    }
    if (ok && name[0] == ':') { /* On the fly: named after its type */
        if (copy_word(name + 1, strlen(name + 1), is_type_char, out_type)) return RCLONE_OK;
        ok = FALSE;
    }
    if (ok && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, out_name, MAX_PATH) > 0) {
        res = rclone_remote_type(rclone_exe, access, options, out_name, out_type, out_error_msg, err_capacity);
    } else {
        res = RCLONE_ERR_JSON_PARSE;
        if (out_error_msg && err_capacity > 0) {
            wcsncpy_s(out_error_msg, err_capacity, L"rclone did not tell what the alias leads to.", _TRUNCATE);
        }
    }
    if (res != RCLONE_OK) out_name[0] = out_type[0] = out_bucket[0] = L'\0';
    return res;
}

static const struct {
    const WCHAR *type, *label;
    const char* key;
} kServices[] = {
    {L"s3", L"provider", "provider"}, {L"webdav", L"vendor", "vendor"}, {L"onedrive", L"drive type", "drive_type"}};

const WCHAR* rclone_service_label(const WCHAR* type) {
    for (size_t i = 0; i < _countof(kServices); ++i) {
        if (wcscmp(type, kServices[i].type) == 0) return kServices[i].label;
    }
    return NULL;
}

typedef struct {
    const char* key;
    WCHAR* value;
} ServiceSearch;

/* The value of a line "<key> = <value>" of `key`, NULL for any other line */
static const char* setting_value(const char* line, size_t len, const char* key, size_t* value_len) {
    size_t key_len = strlen(key);
    if (len > 0 && line[len - 1] == '\r') len--;
    if (len <= key_len + 3 || memcmp(line, key, key_len) != 0 || memcmp(line + key_len, " = ", 3) != 0) return NULL;
    *value_len = len - key_len - 3;
    return line + key_len + 3;
}

/* Copies a service's name into `out` (RCLONE_SERVICE_CHARS) if it is a plain word */
static void copy_service(const char* value, size_t len, WCHAR* out) {
    if (len >= RCLONE_SERVICE_CHARS) return;
    for (size_t i = 0; i < len; ++i) {
        char c = value[i];
        if (!is_letter(c) && !(c >= '0' && c <= '9') && c != '-' && c != '_' && c != '.' && c != ' ') return;
    }
    for (size_t i = 0; i < len; ++i) out[i] = (WCHAR)(unsigned char)value[i];
    out[len] = L'\0';
}

/* The one key wanted; every other line is passed over */
static RcloneResult service_line(const char* line, size_t len, void* ctx) {
    const ServiceSearch* s = (const ServiceSearch*)ctx;
    size_t value_len       = 0;
    const char* value      = setting_value(line, len, s->key, &value_len);
    if (value) copy_service(value, value_len, s->value);
    return RCLONE_OK;
}

typedef struct {
    RcloneRemoteInfo* items;
    size_t count, cap;
    BOOL open; /* The lines belong to the last item */
    WCHAR services[_countof(kServices)][RCLONE_SERVICE_CHARS]; /* Of the last item; its type decides which counts */
} DescribeState;

static void describe_end(DescribeState* st) {
    if (!st->open) return;
    RcloneRemoteInfo* r = &st->items[st->count - 1];
    for (size_t i = 0; i < _countof(kServices); ++i) {
        if (wcscmp(r->type, kServices[i].type) == 0) {
            wcscpy_s(r->service, _countof(r->service), st->services[i]);
        }
    }
    st->open = FALSE;
}

/* The "remote" setting, without what may be secret in it: see RcloneRemoteInfo.leads_to */
static void describe_target(const char* value, size_t len, RcloneRemoteInfo* r) {
    size_t name = 0;
    if (len > 0 && value[0] == ':') { /* On the fly: ":<type>,<options>:<path>" */
        size_t end = 1;
        while (end < len && is_type_char(value[end])) end++;
        WCHAR type[RCLONE_WORD_CHARS];
        if (copy_word(value + 1, end - 1, is_type_char, type)) {
            _snwprintf_s(r->leads_to, _countof(r->leads_to), _TRUNCATE, L":%ls:", type);
            r->path_cut = TRUE;
        }
        return;
    }
    if (len > 0 && len < MAX_PATH &&
        (value[0] == '/' || value[0] == '\\' || (len > 1 && is_letter(value[0]) && value[1] == ':'))) { /* A local path */
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, (int)len, r->leads_to, MAX_PATH - 1);
        r->leads_to[n > 0 ? n : 0] = L'\0';
        return;
    }
    while (name < len && value[name] != ':' && value[name] != ',') name++;
    if (name == len || name >= MAX_PATH || !listing_remote_name_valid(value, name)) return;
    char text[MAX_PATH * 3];
    size_t shown = value[name] == ':' ? len : name; /* With options only the name */
    if (shown + 2 > sizeof(text)) shown = name;
    memcpy(text, value, shown);
    if (shown == name) {
        text[shown++] = ':';
        r->path_cut = TRUE;
    }
    text[shown] = '\0';
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, r->leads_to, MAX_PATH) <= 0) {
        text[name]     = ':';
        text[name + 1] = '\0';
        r->path_cut    = TRUE;
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, r->leads_to, MAX_PATH) <= 0) {
            r->leads_to[0] = L'\0';
        }
    }
    text[name] = '\0';
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, r->behind, MAX_PATH) <= 0) r->behind[0] = L'\0';
}

static RcloneResult describe_line(const char* line, size_t len, void* ctx) {
    DescribeState* st = (DescribeState*)ctx;
    if (len > 0 && line[len - 1] == '\r') len--;
    if (len >= 2 && line[0] == '[' && line[len - 1] == ']') {
        describe_end(st);
        char name[LISTING_NAME_BYTES];
        if (len - 2 >= sizeof(name) || !listing_remote_name_valid(line + 1, len - 2)) return RCLONE_OK;
        memcpy(name, line + 1, len - 2);
        name[len - 2] = '\0';
        if (st->count >= st->cap) {
            size_t cap          = st->cap ? st->cap * 2 : 16;
            RcloneRemoteInfo* p = (RcloneRemoteInfo*)realloc(st->items, cap * sizeof(RcloneRemoteInfo));
            if (!p) return RCLONE_ERR_OUT_OF_MEMORY;
            st->items = p;
            st->cap   = cap;
        }
        RcloneRemoteInfo* r = &st->items[st->count];
        memset(r, 0, sizeof(*r));
        memset(st->services, 0, sizeof(st->services));
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, r->name, MAX_PATH) <= 0) return RCLONE_OK;
        st->count++;
        st->open = TRUE;
        return RCLONE_OK;
    }
    if (!st->open) return RCLONE_OK;
    RcloneRemoteInfo* r = &st->items[st->count - 1];
    size_t value_len    = 0;
    const char* value   = setting_value(line, len, "type", &value_len);
    if (value && !copy_word(value, value_len, is_type_char, r->type)) r->type[0] = L'\0';
    value = setting_value(line, len, "remote", &value_len);
    if (value) describe_target(value, value_len, r);
    for (size_t i = 0; i < _countof(kServices); ++i) {
        value = setting_value(line, len, kServices[i].key, &value_len);
        if (value) copy_service(value, value_len, st->services[i]);
    }
    return RCLONE_OK;
}

RcloneResult rclone_describe_remotes(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    RcloneRemoteInfo** out,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !out || !out_count) return RCLONE_ERR_INVALID_ARG;
    *out       = NULL;
    *out_count = 0;
    DescribeState st;
    memset(&st, 0, sizeof(st));
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    if (options) opts = *options;
    opts.line_proc = describe_line;
    opts.line_ctx  = &st;
    RcloneCommandOutput cmd_out;
    RcloneResult res = run_and_check(rclone_exe, access, L"config redacted", &opts, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) {
        free(st.items);
        return res;
    }
    rclone_free_command_output(&cmd_out);
    describe_end(&st);
    *out       = st.items;
    *out_count = st.count;
    return RCLONE_OK;
}

BOOL rclone_storage_of(const RcloneRemoteInfo* list, size_t count, const WCHAR* remote, RcloneStorage* out) {
    memset(out, 0, sizeof(*out));
    BOOL cut = FALSE;
    for (size_t steps = 0; steps <= count; ++steps) { /* More steps than remotes: a loop */
        const RcloneRemoteInfo* r = NULL;
        for (size_t i = 0; i < count && !r; ++i) {
            if (wcscmp(list[i].name, remote) == 0) r = &list[i];
        }
        if (!r) break;
        if (wcscmp(r->type, L"alias") != 0 && wcscmp(r->type, L"crypt") != 0) {
            wcscpy_s(out->name, _countof(out->name), r->name);
            wcscpy_s(out->type, _countof(out->type), r->type);
            if (cut) out->bucket[0] = L'\0';
            return out->type[0] != L'\0';
        }
        if (r->behind[0] == L'\0') {
            out->bucket[0] = L'\0';
            if (r->leads_to[0] == L':') { /* On the fly: ":<type>:" */
                wcsncpy_s(out->type, _countof(out->type), r->leads_to + 1, _TRUNCATE);
                out->type[wcscspn(out->type, L":")] = L'\0';
            } else if (r->leads_to[0] != L'\0') {
                wcscpy_s(out->type, _countof(out->type), L"local");
            }
            return out->type[0] != L'\0';
        }
        /* The path of a later remote comes before those of the ones that lead to it */
        const WCHAR* path = wcschr(r->leads_to, L':');
        if (path) path += 1 + wcsspn(path + 1, L"/");
        size_t len = path ? wcscspn(path, L"/") : 0;
        cut        = r->path_cut || (cut && len == 0);
        if (wcscmp(r->type, L"crypt") == 0) out->bucket[0] = L'\0'; /* The path in it is encrypted below */
        if (len > 0) wcsncpy_s(out->bucket, _countof(out->bucket), path, len);
        remote = r->behind;
    }
    memset(out, 0, sizeof(*out));
    return FALSE;
}

RcloneResult rclone_remote_service(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    const WCHAR* type,
    WCHAR* out_value,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !remote || !type || !out_value) return RCLONE_ERR_INVALID_ARG;
    out_value[0]         = L'\0';
    ServiceSearch search = {NULL, out_value};
    for (size_t i = 0; i < _countof(kServices); ++i) {
        if (wcscmp(type, kServices[i].type) == 0) search.key = kServices[i].key;
    }
    char name[LISTING_NAME_BYTES];
    size_t name_len = 0;
    if (!search.key || !component_utf8(remote, wcslen(remote), name, sizeof(name), &name_len) ||
        !listing_remote_name_valid(name, name_len)) {
        return RCLONE_ERR_INVALID_ARG;
    }
    WCHAR* quoted = rclone_quote_arg(remote);
    if (!quoted) return RCLONE_ERR_OUT_OF_MEMORY;
    WCHAR args[MAX_PATH * 2 + 64];
    int n = _snwprintf_s(args, _countof(args), _TRUNCATE, L"config redacted -- %ls", quoted);
    free(quoted);
    if (n < 0) return RCLONE_ERR_INVALID_ARG;
    RcloneExecOptions opts;
    memset(&opts, 0, sizeof(opts));
    if (options) opts = *options;
    opts.line_proc = service_line;
    opts.line_ctx  = &search;
    RcloneCommandOutput cmd_out;
    RcloneResult res = run_and_check(rclone_exe, access, args, &opts, &cmd_out, out_error_msg, err_capacity);
    if (res == RCLONE_OK) rclone_free_command_output(&cmd_out);
    return res;
}

RcloneResult rclone_bucket_versioning(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    const WCHAR* bucket,
    WCHAR* out_status,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !remote || !out_status) return RCLONE_ERR_INVALID_ARG;
    out_status[0] = L'\0';
    if (bucket && (bucket[0] == L'\0' || wcschr(bucket, L'\\') != NULL || wcslen(bucket) >= MAX_PATH)) {
        return RCLONE_ERR_INVALID_ARG;
    }
    WCHAR subpath[MAX_PATH + 1] = {0};
    if (bucket) _snwprintf_s(subpath, _countof(subpath), _TRUNCATE, L"\\%ls", bucket);
    RcloneResult res = RCLONE_OK;
    WCHAR* target    = remote_argument(remote, subpath, &res);
    if (!target) return res;
    /* Exactly these arguments: one more would be a versioning status to set */
    WCHAR args[MAX_REMOTE_PATH * 2 + 64];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"backend versioning -- %ls", target);
    free(target);

    RcloneOptions plain; /* The run's options without version_at */
    memset(&plain, 0, sizeof(plain));
    RcloneAccess run = *access;
    if (access->options) {
        plain               = *access->options;
        plain.version_at[0] = L'\0';
        run.options         = &plain;
    }
    RcloneCommandOutput cmd_out;
    res = run_and_check(rclone_exe, &run, args, options, &cmd_out, out_error_msg, err_capacity);
    if (res != RCLONE_OK) return res;
    if (!copy_word(cmd_out.output, cmd_out.length, is_letter, out_status)) {
        out_status[0] = L'\0';
        res           = RCLONE_ERR_JSON_PARSE;
        if (out_error_msg && err_capacity > 0) {
            wcsncpy_s(out_error_msg, err_capacity, L"rclone printed no versioning status.", _TRUNCATE);
        }
    }
    rclone_free_command_output(&cmd_out);
    return res;
}

RcloneResult rclone_copy_file(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const WCHAR* local_dest_path,
    BOOL overwrite,
    BOOL expect_data,
    const FILETIME* mtime,
    DWORD timeout_ms,
    RcloneCopyProgressProc progress_proc,
    void* progress_ctx,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!rclone_exe || !access || !subpath || !local_dest_path || local_dest_path[0] == L'\0') {
        return RCLONE_ERR_INVALID_ARG;
    }
    const WCHAR* sp = subpath;
    while (*sp == L'\\') sp++;
    if (*sp == L'\0') return RCLONE_ERR_INVALID_ARG; /* The remote's root is no file */
    if (!exe_startable(rclone_exe, out_error_msg, err_capacity)) return RCLONE_ERR_SPAWN_FAILED;
    WCHAR folder[CONFIG_MAX_PATH];
    if (!exe_folder(rclone_exe, folder, _countof(folder))) return RCLONE_ERR_INVALID_ARG;

    /* Fail fast, before rclone is started, when the target cannot be replaced */
    DWORD existing = GetFileAttributesW(local_dest_path);
    if (existing != INVALID_FILE_ATTRIBUTES && ((existing & FILE_ATTRIBUTE_DIRECTORY) != 0 || !overwrite)) {
        return RCLONE_ERR_LOCAL_WRITE;
    }

    RcloneResult result = RCLONE_OK;
    WCHAR* target = remote_argument(remote, subpath, &result);
    if (!target) return result;
    WCHAR args[MAX_REMOTE_PATH * 2 + 32];
    _snwprintf_s(args, _countof(args), _TRUNCATE, L"cat -- %ls", target);
    free(target);
    WCHAR* cmd_line = build_command_line(rclone_exe, access, args, &result);
    if (!cmd_line) return result;

    CopyState st;
    memset(&st, 0, sizeof(st));
    st.final_path    = local_dest_path;
    st.overwrite     = overwrite;
    st.hLocal        = INVALID_HANDLE_VALUE;
    st.progress_proc = progress_proc;
    st.progress_ctx  = progress_ctx;
    st.part_path     = make_partial_path(local_dest_path);
    st.chunk         = (char*)malloc(COPY_CHUNK_BYTES);

    size_t env_chars = 0;
    WCHAR* env_block = (st.part_path && st.chunk) ? build_child_environment(access, &env_chars) : NULL;
    if (!env_block) {
        free(cmd_line);
        free(st.part_path);
        free(st.chunk);
        return RCLONE_ERR_OUT_OF_MEMORY;
    }

    HANDLE out_pipe = NULL, err_pipe = NULL, job = NULL;
    PROCESS_INFORMATION pi;
    ULONGLONG started = GetTickCount64();
    log_rclone_start(cmd_line, access);
    BOOL spawned = spawn_hidden(cmd_line, env_block, folder, &out_pipe, &err_pipe, &pi, &job);
    DWORD spawn_error = spawned ? 0 : GetLastError();
    SecureZeroMemory(env_block, env_chars * sizeof(WCHAR));
    free(env_block);
    free(cmd_line);
    if (!spawned) {
        describe_spawn_failure(rclone_exe, spawn_error, out_error_msg, err_capacity);
        free(st.part_path);
        free(st.chunk);
        return RCLONE_ERR_SPAWN_FAILED;
    }
    CloseHandle(pi.hThread);

    ByteBuf err  = {0};
    BOOL out_eof = FALSE;
    BOOL err_eof = FALSE;
    result       = RCLONE_ERR_OUT_OF_MEMORY;

    if (bytebuf_append(&err, "", 0)) {
        ULONGLONG start  = GetTickCount64();
        st.last_poll     = start;
        st.last_activity = start;
        result           = RCLONE_OK;

        for (;;) {
            ULONGLONG before_out = st.written;
            size_t err_got       = 0; /* Also the stderr bytes beyond STDERR_KEEP_BYTES: activity too */

            result = copy_drain_stdout(out_pipe, &st, &out_eof);
            if (result != RCLONE_OK) break;
            if (!drain_pipe(err_pipe, &err, &err_eof, STDERR_KEEP_BYTES, &err_got)) {
                result = RCLONE_ERR_OUT_OF_MEMORY;
                break;
            }

            if (st.written != before_out || err_got != 0) {
                st.last_activity = GetTickCount64();
            } else if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
                result = copy_drain_stdout(out_pipe, &st, &out_eof);
                if (result == RCLONE_OK && !drain_pipe(err_pipe, &err, &err_eof, STDERR_KEEP_BYTES, &err_got)) {
                    result = RCLONE_ERR_OUT_OF_MEMORY;
                }
                break;
            }

            ULONGLONG now = GetTickCount64();
            /* Inactivity timeout: a slow but progressing multi-GB transfer is never aborted */
            if (timeout_ms != 0 && now - st.last_activity >= timeout_ms) {
                result = RCLONE_ERR_TIMEOUT;
                break;
            }
            if (progress_proc && now - st.last_poll >= CANCEL_POLL_MS) {
                st.last_poll = now;
                if (progress_proc(st.written, progress_ctx)) {
                    result = RCLONE_ERR_CANCELLED;
                    break;
                }
            }
        }
    }

    BOOL exited     = FALSE;
    DWORD exit_code = 1;
    if (result == RCLONE_OK) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
        exited = TRUE;
        if (exit_code != 0) {
            if (out_error_msg && err_capacity > 0) {
                ByteBuf empty_out = {0};
                build_error_message(&empty_out, &err, out_error_msg, err_capacity);
            }
            result = classify_failure(exit_code, err.data);
        } else if (expect_data && st.written == 0) {
            if (out_error_msg && err_capacity > 0) {
                _snwprintf_s(out_error_msg, err_capacity, _TRUNCATE,
                             L"rclone sent no data for %ls:%ls, listed as not empty: it is no longer there", remote,
                             sp);
            }
            result = RCLONE_ERR_PATH_NOT_FOUND;
        } else {
            result = copy_commit(&st, mtime);
        }
    } else {
        terminate_tree(job, pi.hProcess);
    }

    /* Any failure: discard the partial data. A pre-existing target file stays untouched. */
    if (st.hLocal != INVALID_HANDLE_VALUE) CloseHandle(st.hLocal);
    if (st.part_created) DeleteFileW(st.part_path);

    log_rclone_end(result, exited, exit_code, started, &err);
    free(st.part_path);
    free(st.chunk);
    free(err.data);
    CloseHandle(out_pipe);
    CloseHandle(err_pipe);
    CloseHandle(pi.hProcess);
    close_job(job, access, exited);
    return result;
}
