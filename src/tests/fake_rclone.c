/*
 * Stand-in for rclone.exe in test_rclone_cli and test_plugin_dll. It answers the commands the
 * plugin runs (version, listremotes, lsjson, lsjson --stat, cat) for a remote "fk:" whose path picks
 * the behaviour ("fk:ok", "fk:missing", ...), so every rclone outcome the plugin distinguishes can be
 * produced without a backend. It is a real Windows program on purpose: rclone_cli.c refuses to
 * start anything without a PE header, batch files included.
 *
 * With FAKE_RCLONE_PASSWORD set, the configuration counts as encrypted with that password: rclone's
 * answers without RCLONE_CONFIG_PASS, or with another one, come first. FAKE_RCLONE_LOG names a file
 * every command line is appended to.
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static void put_out(const char* text) {
    fwrite(text, 1, strlen(text), stdout);
    fflush(stdout);
}

static void put_err(const char* text) {
    fputs(text, stderr);
    fflush(stderr);
}

/* One line of rclone's JSON log (--use-json-log) on stderr */
static void log_json(const char* level, const char* msg) {
    fprintf(stderr, "{\"time\":\"2026-12-21T10:00:00.000000+01:00\",\"level\":\"%s\",\"msg\":\"%s\",\"source\":\"x.go:1\"}\n",
            level, msg);
    fflush(stderr);
}

#define ITEM(path, name, size, time, dir)                                                                          \
    "{\"Path\":\"" path "\",\"Name\":\"" name "\",\"Size\":" size ",\"ModTime\":\"" time "\",\"IsDir\":" dir "}"

/* rclone's answers about an encrypted configuration (fs/config/crypt.go); 0 when the password is right */
static int check_password(void) {
    /* Wide: two passwords the ANSI code page cannot hold would both read as "?" */
    WCHAR want[256] = {0}, got[256] = {0};
    if (GetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", want, _countof(want)) == 0) return 0;
    if (GetEnvironmentVariableW(L"RCLONE_CONFIG_PASS", got, _countof(got)) == 0) {
        log_json("critical", "Failed to load config file \\\"C:\\\\x\\\\rclone.conf\\\": unable to decrypt configuration "
                             "and not allowed to ask for password - set RCLONE_CONFIG_PASS to your configuration password");
        return 1;
    }
    if (wcscmp(want, got) != 0) {
        log_json("error", "Couldn't decrypt configuration, most likely wrong password.");
        log_json("critical", "Failed to load config file \\\"C:\\\\x\\\\rclone.conf\\\": using RCLONE_CONFIG_PASS env "
                             "password, unable to decrypt configuration");
        return 1;
    }
    return 0;
}

/*
 * `lsjson --stat`: the remote's root and "dir" (also "list-file", a folder holding a file of its own
 * name) are folders, "missing" is not there, "garbage" is no rclone object, and any other path is a
 * file named after its last component, of 5 bytes ("empty": 0, "slow": 3), so the plugin copies it
 * and its mode decides what `cat` does
 */
static int stat_mode(const char* mode) {
    if (strcmp(mode, "missing") == 0) {
        log_json("error", "error in Stat: object not found");
        return 3;
    }
    if (strcmp(mode, "garbage") == 0) {
        put_out("{\"Name\":\"x\"}\n");
        return 0;
    }
    if (strcmp(mode, "") == 0) {
        put_out("{\n\t\"Path\": \"\",\n\t\"Name\": \"\",\n\t\"Size\": -1,\n\t\"ModTime\": \"2026-12-21T10:00:00Z\",\n"
                "\t\"IsDir\": true\n}\n");
        return 0;
    }
    if (strcmp(mode, "dir") == 0 || strcmp(mode, "list-file") == 0) {
        printf("{\n\t\"Path\": \"%s\",\n\t\"Name\": \"%s\",\n\t\"Size\": -1,\n"
               "\t\"ModTime\": \"2026-12-20T09:30:00.123456789+01:00\",\n\t\"IsDir\": true\n}\n", mode, mode);
        fflush(stdout);
        return 0;
    }
    const char* slash = strrchr(mode, '/');
    const char* name  = slash ? slash + 1 : mode;
    int size = strcmp(name, "empty") == 0 || strcmp(name, "empty.txt") == 0 ? 0 : strcmp(name, "slow") == 0 ? 3 : 5;
    printf("{\n\t\"Path\": \"%s\",\n\t\"Name\": \"%s\",\n\t\"Size\": %d,\n"
           "\t\"ModTime\": \"2026-12-20T09:30:00.5+01:00\",\n\t\"IsDir\": false\n}\n", mode, name, size);
    fflush(stdout);
    return 0;
}

static int run_mode(const char* cmd, BOOL stat, const char* mode) {
    if (strcmp(cmd, "lsjson") == 0 && stat) return stat_mode(mode);
    if (strcmp(mode, "missing") == 0) {
        log_json("error", "error listing: directory not found");
        return 3;
    }
    if (strcmp(mode, "nofile") == 0) {
        log_json("error", "file not found");
        return 4;
    }
    if (strcmp(mode, "fail") == 0) {
        log_json("notice", "a notice first");
        log_json("error", "Failed to cat: permission denied");
        return 1;
    }
    if (strcmp(mode, "plainfail") == 0) { /* No JSON log: the text itself is the message */
        put_err("2026/12/21 10:00:00 Fatal error: something odd\n");
        return 1;
    }
    if (strcmp(mode, "args") == 0) { /* Every argument, each followed by '|' (filled in by main) */
        return -1;
    }
    if (strcmp(mode, "env") == 0) { /* What the child gets: the password variables and a stray RCLONE_ one */
        char pass[256] = "-", command[512] = "-", stray[64] = "-", marker[64] = "-";
        GetEnvironmentVariableA("RCLONE_CONFIG_PASS", pass, sizeof(pass));
        GetEnvironmentVariableA("RCLONE_PASSWORD_COMMAND", command, sizeof(command));
        GetEnvironmentVariableA("RCLONE_CONFIG_STRAY_TYPE", stray, sizeof(stray));
        GetEnvironmentVariableA("TCRB_TEST_MARKER", marker, sizeof(marker));
        printf("[%s][%s][%s][%s]", pass, command, stray, marker);
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "cwd") == 0) {
        char dir[MAX_PATH] = {0};
        GetCurrentDirectoryA(MAX_PATH, dir);
        put_out(dir);
        return 0;
    }
    if (strcmp(mode, "hang") == 0) { /* Silent for longer than the tests' timeouts */
        Sleep(7000);
        return 0;
    }
    if (strcmp(mode, "sleep") == 0) { /* The helper process of child-*: lives for 20 s unless killed */
        Sleep(20000);
        return 0;
    }
    if (strcmp(mode, "child-hang") == 0 || strcmp(mode, "child-exit") == 0) {
        /* Starts a helper (as rclone starts ssh or a password command), prints its ID, then hangs or exits */
        char self[MAX_PATH], line[MAX_PATH + 32];
        DWORD n = GetModuleFileNameA(NULL, self, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return 97;
        snprintf(line, sizeof(line), "\"%s\" cat -- fk:sleep", self);
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 96;
        char pid[32];
        snprintf(pid, sizeof(pid), "%lu\n", pi.dwProcessId);
        put_out(pid);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (strcmp(mode, "child-hang") == 0) Sleep(20000);
        return 0;
    }

    if (strcmp(cmd, "cat") == 0) {
        if (strcmp(mode, "ok") == 0 || strcmp(mode, "dir/a.txt") == 0) {
            put_out("hello");
            return 0;
        }
        if (strcmp(mode, "empty") == 0 || strcmp(mode, "dir/empty.txt") == 0) return 0;
        if (strcmp(mode, "partial") == 0) {
            put_out("partial-data");
            log_json("error", "Failed to cat: unexpected EOF");
            return 1;
        }
        if (strcmp(mode, "slow") == 0) { /* A byte every second: slow, but never inactive for long */
            for (const char* p = "abc"; *p != '\0'; ++p) {
                char one[2] = {*p, '\0'};
                put_out(one);
                Sleep(1000);
            }
            return 0;
        }
        if (strcmp(mode, "dir") == 0) { /* What rclone does with a folder: every file below it */
            put_out("hello");
            return 0;
        }
        return 98;
    }

    if (strcmp(cmd, "lsjson") == 0) {
        if (strcmp(mode, "") == 0 || strcmp(mode, "dir") == 0 || strcmp(mode, "list") == 0) {
            put_out("[\n");
            put_out(ITEM("dir", "dir", "-1", "2026-12-20T09:30:00.123456789+01:00", "true") ",\n");
            put_out(ITEM("a.txt", "a.txt", "5", "2026-12-20T09:30:00.5+01:00", "false") ",\n");
            put_out(ITEM("empty.txt", "empty.txt", "0", "2026-12-20T09:30:00Z", "false") ",\n");
            put_out(ITEM("doc", "doc", "-1", "2026-12-20T09:30:00Z", "false") ",\n"); /* A Google doc: size unknown */
            put_out(ITEM("dots", "..", "1", "2026-12-20T09:30:00Z", "false") ",\n");  /* Never listed */
            put_out(ITEM("slash", "a\\\\b", "1", "2026-12-20T09:30:00Z", "false") ",\n");
            put_out(ITEM("\\u65e5\\u672c \\\"q\\\".txt", "\\u65e5\\u672c \\\"q\\\".txt", "7", "bad time", "false") "\n");
            put_out("]\n");
            return 0;
        }
        if (strcmp(mode, "list-file") == 0 || strcmp(mode, "file") == 0) {
            /* rclone lists a file given as the path as the file itself: "file" is one, "list-file" a
               folder that holds a file of its own name (see stat_mode) */
            printf("[\n{\"Path\":\"%s\",\"Name\":\"%s\",\"Size\":3,\"ModTime\":\"2026-12-20T09:30:00Z\","
                   "\"IsDir\":false}\n]\n", mode, mode);
            fflush(stdout);
            return 0;
        }
        if (strcmp(mode, "list-empty") == 0) {
            put_out("[\n]\n");
            return 0;
        }
        if (strcmp(mode, "list-nocomma") == 0) {
            put_out("[\n" ITEM("a", "a", "1", "2026-12-20T09:30:00Z", "false") "\n"
                    ITEM("b", "b", "1", "2026-12-20T09:30:00Z", "false") "\n]\n");
            return 0;
        }
        if (strcmp(mode, "list-truncated") == 0) {
            put_out("[\n" ITEM("a", "a", "1", "2026-12-20T09:30:00Z", "false") ",\n");
            return 0;
        }
        if (strcmp(mode, "list-trailing") == 0) {
            put_out("[\n]\n{}\n");
            return 0;
        }
        if (strcmp(mode, "list-many") == 0) { /* 50000 entries */
            put_out("[\n");
            char line[256];
            for (int i = 0; i < 50000; ++i) {
                snprintf(line, sizeof(line), "{\"Path\":\"f%05d\",\"Name\":\"f%05d\",\"Size\":%d,"
                         "\"ModTime\":\"2026-12-20T09:30:00Z\",\"IsDir\":false}%s\n", i, i, i, i < 49999 ? "," : "");
                fwrite(line, 1, strlen(line), stdout);
            }
            put_out("]\n");
            return 0;
        }
        if (strcmp(mode, "list-longline") == 0) { /* 17 MiB without a line break */
            static char block[1024 * 1024];
            memset(block, 'x', sizeof(block));
            put_out("[\n");
            for (int i = 0; i < 17; ++i) fwrite(block, 1, sizeof(block), stdout);
            fflush(stdout);
            return 0;
        }
        return 98;
    }
    return 99;
}

int main(int argc, char** argv) {
    /* The bytes must reach the copy target exactly as written, without a text-mode "\n" -> "\r\n" */
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
        put_err("fake_rclone: cannot switch stdout to binary mode\n");
        return 98;
    }
    char log_path[MAX_PATH];
    if (GetEnvironmentVariableA("FAKE_RCLONE_LOG", log_path, sizeof(log_path)) > 0) {
        FILE* f = NULL;
        if (fopen_s(&f, log_path, "ab") == 0 && f) {
            for (int i = 1; i < argc; ++i) fprintf(f, "%s%s", argv[i], i + 1 < argc ? "|" : "\n");
            fclose(f);
        }
    }

    /* The subcommand: the first argument that is not an option (the options the plugin gives a value) */
    const char* cmd = "";
    BOOL stat = FALSE;
    const char* target = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--config") == 0 || strcmp(argv[i], "--contimeout") == 0 ||
            strcmp(argv[i], "--low-level-retries") == 0 || strcmp(argv[i], "--drive-export-formats") == 0) {
            i++;
        } else if (strcmp(argv[i], "--") == 0) {
            target = i + 1 < argc ? argv[i + 1] : NULL;
            break;
        } else if (strcmp(argv[i], "--stat") == 0) {
            stat = TRUE;
        } else if (strncmp(argv[i], "--", 2) != 0 && cmd[0] == '\0') {
            cmd = argv[i];
        }
    }

    if (strcmp(cmd, "version") == 0) {
        /* FAKE_RCLONE_VERSION sets the version; FAKE_RCLONE_VERSION_TEXT prints something else;
           FAKE_RCLONE_VERSION_HANG never answers in time */
        if (GetEnvironmentVariableA("FAKE_RCLONE_VERSION_HANG", NULL, 0) > 0) Sleep(20000);
        char version[64] = "1.75.1";
        GetEnvironmentVariableA("FAKE_RCLONE_VERSION", version, sizeof(version));
        if (GetEnvironmentVariableA("FAKE_RCLONE_VERSION_TEXT", NULL, 0) > 0) {
            put_out("Something else entirely\n");
            return 0;
        }
        printf("rclone v%s\n- os/version: Microsoft Windows 11 (64 bit)\n- go/version: go1.26.4\n", version);
        return 0;
    }
    if (check_password() != 0) return 1;

    if (strcmp(cmd, "listremotes") == 0) {
        char which[32] = "";
        GetEnvironmentVariableA("FAKE_RCLONE_REMOTES", which, sizeof(which));
        if (strcmp(which, "garbage") == 0) {
            put_out("fk:\nloc:\n");
            return 0;
        }
        put_out("[{\"name\":\"fk\",\"type\":\"local\",\"source\":\"file\",\"description\":\"\"},"
                "{\"name\":\"My Drive\",\"type\":\"drive\",\"source\":\"file\",\"description\":\"x\"},"
                "{\"name\":\"fromenv\",\"type\":\"local\",\"source\":\"environment\",\"description\":\"\"},"
                "{\"name\":\"-dash\",\"type\":\"local\",\"source\":\"file\",\"description\":\"\"},"
                "{\"name\":\"\\u010de\\u0161tina\",\"type\":\"alias\",\"source\":\"file\",\"description\":\"\"}]\n");
        return 0;
    }
    if (!target || strncmp(target, "fk:", 3) != 0) {
        log_json("critical", "Failed to create file system for \\\"x:\\\": didn't find section in config file (\\\"x\\\")");
        return 1;
    }
    int rc = run_mode(cmd, stat, target + 3);
    if (rc == -1) {
        for (int i = 1; i < argc; ++i) {
            put_out(argv[i]);
            put_out("|");
        }
        rc = 0;
    }
    return rc;
}
