/*
 * Stand-in for rclone.exe in test_rclone_cli and test_plugin_dll. It answers the commands the
 * plugin runs (version, listremotes, lsjson, lsjson --stat, cat) for a remote "fk:" whose path picks
 * the behaviour ("fk:ok", "fk:missing", ...), so every rclone outcome the plugin distinguishes can be
 * produced without a backend. It is a real Windows program on purpose: rclone_cli.c refuses to
 * start anything without a PE header, batch files included.
 *
 * With FAKE_RCLONE_PASSWORD set, the configuration counts as encrypted with that password: rclone's
 * answers without RCLONE_CONFIG_PASS, or with another one, come first. FAKE_RCLONE_LOG names a file
 * every command line is appended to. FAKE_RCLONE_F_TYPE sets the type listremotes gives "fk" (local).
 * `backend versioning -- fk:<bucket>` prints "Enabled" for bucket ver-on, "Unversioned" for ver-off
 * and fails for any other; with anything after the target (what would set versioning) it prints
 * VERSIONING SET and fails, so that a test sees it. With "fk" of type alias, `backend features -- fk:`
 * names FAKE_RCLONE_F_BEHIND as the remote behind it, starting in demo-bucket/dir; fails without one.
 *
 * The folder "vers" holds report.docx and other.txt; with --s3-versions it lists their earlier
 * versions as rclone names them (report-v2026-12-01-120000-250.docx) and a folder named like one.
 * `cat` of vers/report.docx prints the --s3-version-at time it was given, or "now". rclone refuses
 * --s3-versions together with --s3-version-at, and so does the fake. "vers" also held gone.txt,
 * deleted since: only its earlier versions are listed, and with --s3-version-deleted the deletion
 * markers of both files (empty versions) and an empty version other.txt really had; the folder
 * "olddir", whose files are all deleted, is listed only with versions.
 *
 * `lsjson --stat --metadata` adds a MIME type, a storage class and metadata (one value with control
 * and text-reordering characters), `--hash` an MD5. `size --json` of "dir" counts 3 files of 12345
 * bytes, one of unknown size; of "slowdir" (a folder) it first sleeps 20 s. `about --json` of the
 * remote tells a total, used and free space.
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

static BOOL g_metadata, g_hash; /* lsjson --metadata, --hash */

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
 * name, and the buckets "ver-on" and "ver-off") are folders, "missing" is not there, "garbage" is no rclone object, and any other path is a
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
    if (strcmp(mode, "dir") == 0 || strcmp(mode, "list-file") == 0 || strcmp(mode, "ver-on") == 0 ||
        strcmp(mode, "ver-off") == 0 || strcmp(mode, "vers") == 0 || strcmp(mode, "slowdir") == 0) {
        printf("{\n\t\"Path\": \"%s\",\n\t\"Name\": \"%s\",\n\t\"Size\": -1,\n"
               "\t\"ModTime\": \"2026-12-20T09:30:00.123456789+01:00\",\n\t\"IsDir\": true\n}\n", mode, mode);
        fflush(stdout);
        return 0;
    }
    const char* slash = strrchr(mode, '/');
    const char* name  = slash ? slash + 1 : mode;
    if (strcmp(mode, "vers/gone.txt") == 0) {
        log_json("error", "error in Stat: object not found");
        return 3;
    }
    int size = strcmp(name, "empty") == 0 || strcmp(name, "empty.txt") == 0 ? 0 : strcmp(name, "slow") == 0 ? 3 : 5;
    printf("{\n\t\"Path\": \"%s\",\n\t\"Name\": \"%s\",\n\t\"Size\": %d,\n", mode, name, size);
    if (g_metadata) put_out("\t\"MimeType\": \"text/plain\",\n");
    put_out("\t\"ModTime\": \"2026-12-20T09:30:00.5+01:00\",\n\t\"IsDir\": false");
    if (g_hash) put_out(",\n\t\"Hashes\": {\n\t\t\"md5\": \"5d41402abc4b2a76b9719d911017c592\"\n\t}");
    if (g_metadata) {
        put_out(",\n\t\"Tier\": \"STANDARD\",\n\t\"Metadata\": {\n\t\t\"btime\": \"2026-12-20T08:30:00.5Z\",\n"
                "\t\t\"x-amz-meta-note\": \"line1\\nline2\\u202egnp.exe\"\n\t}");
    }
    put_out("\n}\n");
    fflush(stdout);
    return 0;
}

static int run_mode(const char* cmd, BOOL stat, const char* mode) {
    if (strcmp(cmd, "size") == 0) {
        if (strcmp(mode, "garbage") == 0) {
            put_out("{\"count\":1}\n");
            return 0;
        }
        if (strcmp(mode, "slowdir") == 0) Sleep(20000);
        if (strcmp(mode, "dir") == 0 || strcmp(mode, "slowdir") == 0 || strcmp(mode, "") == 0) {
            put_out("{\"count\":3,\"bytes\":12345,\"sizeless\":1}\n");
            return 0;
        }
    }
    if (strcmp(cmd, "about") == 0 && strcmp(mode, "") == 0) {
        put_out("{\n\t\"total\": 1099511627776,\n\t\"used\": 1073741824,\n\t\"free\": 1098437885952\n}\n");
        return 0;
    }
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

/*
 * `lsjson -R`: everything below a folder. "folders" lists the folders empty, gone, live and marked
 * and a file "empty", as rclone does whatever is in them; as of a time only live/ and the object
 * "marked/" are there, among the versions only gone/ has a deleted file. "folders-slow" takes 20 s,
 * "folders-fail" fails.
 */
static int list_below(const char* mode, BOOL versions) {
    if (strcmp(mode, "folders-slow") == 0) Sleep(20000);
    if (strcmp(mode, "folders-fail") == 0) {
        log_json("error", "AccessDenied");
        return 1;
    }
    if (strcmp(mode, "vers") == 0) {
        put_out(versions ? "[\n" ITEM("olddir/x-v2026-11-01-080000-000.txt", "x-v2026-11-01-080000-000.txt", "7", "",
                                      "false") ",\n" ITEM("report-v2026-10-01-000000-000.docx/y-v2026-11-01-080000-000.txt",
                                                          "y-v2026-11-01-080000-000.txt", "7", "", "false") "\n]\n"
                         : "[\n]\n");
        return 0;
    }
    if (strcmp(mode, "clash") == 0) {
        put_out("[\n" ITEM("both/y-v2026-11-01-080000-000.txt", "y-v2026-11-01-080000-000.txt", "7", "", "false") ",\n"
                ITEM("gone/y-v2026-11-01-080000-000.txt", "y-v2026-11-01-080000-000.txt", "7", "", "false") "\n]\n");
        return 0;
    }
    if (strncmp(mode, "folders", 7) == 0) {
        put_out("[\n" ITEM("empty", "empty", "3", "", "false") ",\n");
        if (versions) {
            put_out(ITEM("gone/sub/a-v2026-11-01-080000-000.txt", "a-v2026-11-01-080000-000.txt", "7", "", "false") ",\n");
        }
        put_out(ITEM("live/b.txt", "b.txt", "5", "", "false") ",\n");
        if (versions) put_out(ITEM("live/b-v2026-11-01-080000-000.txt", "b-v2026-11-01-080000-000.txt", "5", "", "false") ",\n");
        put_out(ITEM("marked", "marked", "0", "", "true") "\n]\n");
        return 0;
    }
    put_out("[\n" ITEM("dir/x.txt", "x.txt", "5", "", "false") "\n]\n");
    return 0;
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
    const char* sub    = ""; /* The backend command */
    int after_end      = 0;  /* Arguments after the target */
    const char* version_at = NULL;
    BOOL versions          = FALSE;
    BOOL version_deleted   = FALSE;
    BOOL recurse           = FALSE;
    const char* include    = NULL;
    BOOL max_depth         = FALSE;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--s3-version-at") == 0 && i + 1 < argc) version_at = argv[i + 1];
        if (strcmp(argv[i], "--s3-versions") == 0) versions = TRUE;
        if (strcmp(argv[i], "--s3-version-deleted") == 0) version_deleted = TRUE;
        if (strcmp(argv[i], "--include") == 0 && i + 1 < argc) include = argv[i + 1];
        if (strcmp(argv[i], "--max-depth") == 0) max_depth = TRUE;
        if (strcmp(argv[i], "--metadata") == 0) g_metadata = TRUE;
        if (strcmp(argv[i], "--hash") == 0) g_hash = TRUE;
        if (strcmp(argv[i], "--config") == 0 || strcmp(argv[i], "--contimeout") == 0 ||
            strcmp(argv[i], "--low-level-retries") == 0 || strcmp(argv[i], "--drive-export-formats") == 0 ||
            strcmp(argv[i], "--include") == 0 || strcmp(argv[i], "--max-depth") == 0 ||
            strcmp(argv[i], "--s3-version-at") == 0 || strcmp(argv[i], "--b2-version-at") == 0) {
            i++;
        } else if (strcmp(argv[i], "--") == 0) {
            target    = i + 1 < argc ? argv[i + 1] : NULL;
            after_end = argc - i - 2;
            break;
        } else if (strcmp(argv[i], "-R") == 0) {
            recurse = TRUE;
        } else if (strcmp(argv[i], "--stat") == 0) {
            stat = TRUE;
        } else if (strncmp(argv[i], "--", 2) != 0 && cmd[0] == '\0') {
            cmd = argv[i];
        } else if (strncmp(argv[i], "--", 2) != 0 && sub[0] == '\0') {
            sub = argv[i];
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
        char f_type[32] = "local";
        GetEnvironmentVariableA("FAKE_RCLONE_F_TYPE", f_type, sizeof(f_type));
        printf("[{\"name\":\"fk\",\"type\":\"%s\",\"source\":\"file\",\"description\":\"\"},", f_type);
        fflush(stdout);
        if (GetEnvironmentVariableA("FAKE_RCLONE_F_STORE", NULL, 0) > 0) {
            put_out("{\"name\":\"cr\",\"type\":\"crypt\",\"source\":\"file\",\"description\":\"\"},");
        }
        put_out(
                "{\"name\":\"My Drive\",\"type\":\"drive\",\"source\":\"file\",\"description\":\"x\"},"
                "{\"name\":\"fromenv\",\"type\":\"local\",\"source\":\"environment\",\"description\":\"\"},"
                "{\"name\":\"-dash\",\"type\":\"local\",\"source\":\"file\",\"description\":\"\"},"
                "{\"name\":\"\\u010de\\u0161tina\",\"type\":\"alias\",\"source\":\"file\",\"description\":\"\"}]\n");
        return 0;
    }
    if (strcmp(cmd, "config") == 0) { /* Of a remote's settings only the provider (vendor...) is for the plugin */
        char f_type[32] = "local";
        GetEnvironmentVariableA("FAKE_RCLONE_F_TYPE", f_type, sizeof(f_type));
        if (strcmp(sub, "redacted") == 0 && !target) { /* The whole file; HUSH: what must not get out */
            char store[128] = ""; /* What fk, or cr that fk is an alias of, stores on */
            if (GetEnvironmentVariableA("FAKE_RCLONE_F_STORE", store, sizeof(store)) > 0) {
                if (strcmp(store, "fail") == 0) return 1;
                printf("[fk]\ntype = %s\nremote = %s\npassword = XXX\n\n[cr]\ntype = crypt\nremote = %s\n\n", f_type,
                       strcmp(f_type, "alias") == 0 ? "cr:dir" : store, store);
                fflush(stdout);
            }
            put_out("[demo]\ntype = s3\nprovider = Ceph\naccess_key_id = XXX\nunknown = HUSH\n\n"
                    "[bucket]\ntype = alias\nremote = demo:demo-bucket\n\n"
                    "[secret]\nremote = bucket:enc\ntype = crypt\npassword = XXX\n\n"
                    "[with options]\ntype = alias\nremote = demo,secret_access_key=HUSH:x\n\n"
                    "[fly]\ntype = alias\nremote = :s3,secret_access_key=HUSH:x\n\n"
                    "[folder]\ntype = alias\nremote = C:/data\n\n[loop]\ntype = alias\nremote = loop:\n\n"
                    "[-bad]\ntype = s3\nprovider = HUSH\n\n[cloud]\ntype = webdav\nvendor = nextcloud\n"
                    "### Double check the config for sensitive info before posting publicly\n");
            return 0;
        }
        if (strcmp(sub, "redacted") != 0 || !target || after_end != 0) return 98;
        printf("[%s]\ntype = %s\nprovider = Ceph\nvendor = next\"cloud\nsecret_access_key = XXX\n"
               "### Double check the config for sensitive info before posting publicly\n", target, f_type);
        return 0;
    }
    if (strcmp(cmd, "backend") == 0 && strcmp(sub, "versioning") == 0 && after_end == 0 && target &&
        strncmp(target, "demo:", 5) == 0) { /* The remote a crypt remote stores on */
        put_out(strcmp(target, "demo:demo-bucket") == 0 ? "Enabled\n" : "Unversioned\n");
        return 0;
    }
    if (!target || strncmp(target, "fk:", 3) != 0) {
        log_json("critical", "Failed to create file system for \\\"x:\\\": didn't find section in config file (\\\"x\\\")");
        return 1;
    }
    if (strcmp(cmd, "backend") == 0 && strcmp(sub, "features") == 0) {
        char f_type[32] = "", behind[64] = "";
        GetEnvironmentVariableA("FAKE_RCLONE_F_TYPE", f_type, sizeof(f_type));
        GetEnvironmentVariableA("FAKE_RCLONE_F_BEHIND", behind, sizeof(behind));
        if (strcmp(f_type, "alias") != 0 || strcmp(target, "fk:") != 0 || after_end != 0 || behind[0] == '\0') {
            log_json("critical", "Failed to create file system for \\\"fk:\\\": the fake leads nowhere");
            return 1;
        }
        printf("{\n\t\"Name\": \"%s\",\n\t\"Root\": \"demo-bucket/dir\",\n\t\"String\": \"S3 bucket demo-bucket\",\n"
               "\t\"Hashes\": [\n\t\t\"md5\"\n\t],\n\t\"Features\": {\n\t\t\"About\": false\n\t},\n\t\"MetadataInfo\": null\n}\n",
               behind);
        return 0;
    }
    if (strcmp(cmd, "backend") == 0) {
        if (strcmp(sub, "versioning") != 0 || after_end != 0) {
            put_out("VERSIONING SET\n");
            return 9;
        }
        if (strcmp(target, "fk:ver-on") == 0 || strcmp(target, "fk:") == 0) { /* "fk:": an alias to a bucket */
            put_out("\"Enabled\"\n");
            return 0;
        }
        if (strcmp(target, "fk:ver-off") == 0) {
            put_out("Unversioned\n");
            return 0;
        }
        log_json("error", "AccessDenied: no permission to read the versioning of the bucket");
        return 1;
    }
    const char* mode = target + 3;
    if (version_deleted && !versions) {
        log_json("critical", "the fake refuses --s3-version-deleted without --s3-versions");
        return 1;
    }
    if (versions && version_at) {
        log_json("critical", "Failed to create file system: s3: can't use --s3-versions and --s3-version-at at the same time");
        return 1;
    }
    if (recurse && include) { /* A folder beside a file of its name, read through the one above */
        put_out("[\n");
        if (strcmp(mode, "clash") == 0 && strcmp(include, "/both/**") == 0) {
            put_out(ITEM("both", "both", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                    ITEM("both/sub", "sub", "-1", "2026-12-20T09:30:00Z", "true") ",\n");
            if (versions) {
                put_out(ITEM("both/y-v2026-11-01-080000-000.txt", "y-v2026-11-01-080000-000.txt", "7",
                             "2026-11-01T08:00:00Z", "false") ",\n");
            }
            if (versions && !max_depth) {
                put_out(ITEM("both/sub/q-v2026-11-01-080000-000.txt", "q-v2026-11-01-080000-000.txt", "7",
                             "2026-11-01T08:00:00Z", "false") ",\n");
            }
            put_out(ITEM("both/latest both", "latest both", "4", "2026-12-20T09:30:00Z", "false") "\n");
        }
        if (strcmp(mode, "clash") == 0 && strcmp(include, "/[x]/**") == 0) return 1; /* Not escaped */
        if (strcmp(mode, "clash") == 0 && strcmp(include, "/\\[x\\]/**") == 0) {
            put_out(ITEM("[x]/in.txt", "in.txt", "4", "2026-12-20T09:30:00Z", "false") "\n");
        }
        put_out("]\n");
        return 0;
    }
    if (recurse && strcmp(mode, "clash/both") == 0) {
        put_out("[\n" ITEM("both", "both", "3", "2026-12-20T09:30:00Z", "false") "\n]\n");
        return 0;
    }
    if (recurse) return list_below(mode, versions);
    if (strcmp(cmd, "lsjson") == 0 && (strcmp(mode, "clash/both") == 0 || strcmp(mode, "clash/[x]") == 0)) {
        const char* name = mode + 6;
        if (!stat) put_out("[\n");
        printf(ITEM("%s", "%s", "3", "2026-12-20T09:30:00Z", "false") "\n", name, name);
        fflush(stdout);
        if (!stat) put_out("]\n");
        return 0;
    }
    if (stat && strcmp(mode, "clash/both/latest both") == 0) {
        put_out(ITEM("latest both", "latest both", "4", "2026-12-20T09:30:00Z", "false") "\n");
        return 0;
    }
    if (strcmp(cmd, "cat") == 0 && strncmp(mode, "clash/both", 10) == 0) {
        put_out(strcmp(mode, "clash/both") == 0 ? "abc" : "real");
        return 0;
    }
    if (strncmp(mode, "folders", 7) == 0 && strcmp(cmd, "lsjson") == 0 && !stat) {
        put_out("[\n" ITEM("empty", "empty", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                ITEM("gone", "gone", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                ITEM("live", "live", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                ITEM("marked", "marked", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                ITEM("empty", "empty", "3", "2026-12-20T09:30:00Z", "false") "\n]\n");
        return 0;
    }
    /* Files beside folders of the same names: "both" is there now, "gone" is deleted */
    if (strcmp(mode, "clash") == 0 && strcmp(cmd, "lsjson") == 0 && !stat) {
        put_out("[\n" ITEM("both", "both", "-1", "2026-12-20T09:30:00Z", "true") ",\n"
                ITEM("gone", "gone", "-1", "2026-12-20T09:30:00Z", "true") ",\n");
        if (versions) {
            put_out(ITEM("both-v2026-11-01-080000-000", "both-v2026-11-01-080000-000", "7", "2026-11-01T08:00:00Z", "false") ",\n"
                    ITEM("gone-v2026-11-01-080000-000", "gone-v2026-11-01-080000-000", "7", "2026-11-01T08:00:00Z", "false") ",\n");
        }
        put_out(ITEM("both", "both", "3", "2026-12-20T09:30:00Z", "false") "\n]\n");
        return 0;
    }
    if (strcmp(mode, "clash/gone") == 0 && strcmp(cmd, "lsjson") == 0 && !stat) {
        put_out("[\n" ITEM("y-v2026-11-01-080000-000.txt", "y-v2026-11-01-080000-000.txt", "7", "2026-11-01T08:00:00Z",
                           "false") "\n]\n");
        return 0;
    }
    if (strcmp(mode, "vers") == 0 && strcmp(cmd, "lsjson") == 0 && !stat) {
        put_out("[\n" ITEM("report.docx", "report.docx", "5", "2026-12-20T09:30:00Z", "false") ",\n");
        if (versions) {
            put_out(ITEM("olddir", "olddir", "-1", "2026-12-20T09:30:00Z", "true") ",\n");
            put_out(ITEM("gone-v2026-11-01-080000-000.txt", "gone-v2026-11-01-080000-000.txt", "7",
                         "2026-11-01T08:00:00Z", "false") ",\n");
            put_out(ITEM("gone-v2026-10-01-080000-000.txt", "gone-v2026-10-01-080000-000.txt", "6",
                         "2026-10-01T08:00:00Z", "false") ",\n");
            put_out(ITEM("other-v2026-06-01-000000-000.txt", "other-v2026-06-01-000000-000.txt", "0",
                         "2026-06-01T00:00:00Z", "false") ",\n");
            if (version_deleted) {
                put_out(ITEM("gone-v2026-11-15-100000-500.txt", "gone-v2026-11-15-100000-500.txt", "0",
                             "2026-11-15T10:00:00.5Z", "false") ",\n");
                put_out(ITEM("report-v2026-11-20-000000-000.docx", "report-v2026-11-20-000000-000.docx", "0",
                             "2026-11-20T00:00:00Z", "false") ",\n");
            }
            put_out(ITEM("report-v2026-12-01-120000-250.docx", "report-v2026-12-01-120000-250.docx", "4",
                         "2026-12-01T12:00:00.25Z", "false") ",\n");
            put_out(ITEM("report-v2026-07-01-090000-000.docx", "report-v2026-07-01-090000-000.docx", "3",
                         "2026-07-01T09:00:00Z", "false") ",\n");
            put_out(ITEM("report-v2026-10-01-000000-000.docx", "report-v2026-10-01-000000-000.docx", "-1",
                         "2026-10-01T00:00:00Z", "true") ",\n");
            put_out(ITEM("other-v2026-12-01-120000-250.txt", "other-v2026-12-01-120000-250.txt", "2",
                         "2026-12-01T12:00:00.25Z", "false") ",\n");
        }
        put_out(ITEM("other.txt", "other.txt", "2", "2026-12-20T09:30:00Z", "false") "\n]\n");
        return 0;
    }
    if ((strcmp(mode, "vers/gone.txt") == 0 && strcmp(cmd, "lsjson") == 0 && !stat) ||
        (stat && strncmp(mode, "vers/report.docx/", 17) == 0)) {
        log_json("error", "error listing: directory not found");
        return 3;
    }
    if (strcmp(mode, "vers/gone.txt") == 0 && strcmp(cmd, "cat") == 0) {
        put_out(version_at ? version_at : "now");
        return version_at ? 0 : 3;
    }
    if (strncmp(mode, "vers/", 5) == 0 && strchr(mode + 5, '/') == NULL && strcmp(cmd, "lsjson") == 0 && !stat) {
        printf("[\n{\"Path\":\"%s\",\"Name\":\"%s\",\"Size\":5,\"ModTime\":\"2026-12-20T09:30:00Z\",\"IsDir\":false}\n]\n",
               mode + 5, mode + 5);
        fflush(stdout);
        return 0;
    }
    if (strcmp(mode, "vers/report.docx") == 0 && strcmp(cmd, "cat") == 0) {
        put_out(version_at ? version_at : "now");
        return 0;
    }
    if (strcmp(mode, "folders/empty") == 0 && strcmp(cmd, "cat") == 0) { /* The file beside the folder */
        put_out("abc");
        return 0;
    }
    int rc = run_mode(cmd, stat, mode);
    if (rc == -1) {
        for (int i = 1; i < argc; ++i) {
            put_out(argv[i]);
            put_out("|");
        }
        rc = 0;
    }
    return rc;
}
