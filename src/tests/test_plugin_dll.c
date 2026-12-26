/*
 * Black-box test of the built plugin DLL: it is loaded the way Total Commander loads it
 * (LoadLibrary + GetProcAddress) and driven through the exported WFX entry points only.
 * Expects the plugin (TCRcloneBrowser.wfx64 or TCRcloneBrowser.wfx, matching this test's bitness),
 * fake_rclone.exe and the staged pluginst.inf in the directory of this executable, where the build
 * puts them; skipped when the plugin is absent, e.g. in AddressSanitizer test runs. The live test
 * reads tmp\rclone.exe relative to the current directory, which the build sets to the repository
 * root, and is skipped without it.
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#include <crtdbg.h>
#endif
#include <string.h>
#include <wchar.h>
#include "version.h"

/* Full paths of the built plugin, the fake rclone and the staged pluginst.inf next to this executable */
static WCHAR g_plugin_dll[MAX_PATH];
static WCHAR g_fake_rclone[MAX_PATH];
static WCHAR g_pluginst_inf[MAX_PATH];

static int g_tests_run    = 0;
static int g_tests_failed = 0;

/* The last check that finished, for the watchdog (see watchdog_thread) */
static volatile LONG g_checks_done = 0;
static const char* volatile g_last_check_function = "main";
static volatile LONG g_last_check_line = 0;
static const char* volatile g_last_check = "(none yet)";
#define CHECK_DONE(msg) do { \
    g_last_check_function = __FUNCTION__; \
    g_last_check_line     = __LINE__; \
    g_last_check          = (msg); \
    InterlockedIncrement(&g_checks_done); \
} while (0)

#define EXPECT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        printf("[FAIL] %s:%d: %s\n", __FUNCTION__, __LINE__, (msg)); \
        g_tests_failed++; \
        CHECK_DONE(msg); \
        return; \
    } \
    CHECK_DONE(msg); \
} while (0)

#define EXPECT_WSTR_EQ(actual, expected, msg) do { \
    g_tests_run++; \
    if (wcscmp((actual), (expected)) != 0) { \
        printf("[FAIL] %s:%d: %s (expected '%ls', got '%ls')\n", \
               __FUNCTION__, __LINE__, (msg), (expected), (actual)); \
        g_tests_failed++; \
        CHECK_DONE(msg); \
        return; \
    } \
    CHECK_DONE(msg); \
} while (0)

/* Local copies of the WFX constants and prototypes (the plugin is only reachable through GetProcAddress) */
#define RT_Password            2
#define RT_MsgOK               8
#define MSGTYPE_CONNECT        1
#define MSGTYPE_DISCONNECT     2
#define MSGTYPE_IMPORTANTERROR 6

#define FS_FILE_OK             0
#define FS_FILE_EXISTS         1
#define FS_FILE_NOTFOUND       2
#define FS_FILE_READERROR      3
#define FS_FILE_WRITEERROR     4
#define FS_FILE_USERABORT      5
#define FS_FILE_NOTSUPPORTED   6
#define FS_EXEC_OK             0
#define FS_EXEC_ERROR          1
#define FS_EXEC_YOURSELF       (-1)
#define FS_EXEC_SYMLINK        (-2)

#define FS_COPYFLAGS_OVERWRITE 1
#define FS_COPYFLAGS_RESUME    2
#define FS_COPYFLAGS_MOVE      4

typedef struct {
    int size;
    DWORD PluginInterfaceVersionLow;
    DWORD PluginInterfaceVersionHi;
    char DefaultIniName[MAX_PATH];
} DefaultParams;

typedef struct {
    DWORD SizeLow;
    DWORD SizeHigh;
    FILETIME LastWriteTime;
    int Attr;
} RemoteInfo;

typedef int    (__stdcall *PFN_InitW)(int, void*, void*, void*);
typedef void   (__stdcall *PFN_GetDefRootName)(char*, int);
typedef void   (__stdcall *PFN_SetDefaultParams)(DefaultParams*);
typedef HANDLE (__stdcall *PFN_FindFirstW)(WCHAR*, WIN32_FIND_DATAW*);
typedef HANDLE (__stdcall *PFN_FindFirst)(char*, WIN32_FIND_DATAA*);
typedef BOOL   (__stdcall *PFN_FindNextW)(HANDLE, WIN32_FIND_DATAW*);
typedef int    (__stdcall *PFN_FindClose)(HANDLE);
typedef int    (__stdcall *PFN_GetFile)(char*, char*, int, RemoteInfo*);
typedef int    (__stdcall *PFN_GetFileW)(WCHAR*, WCHAR*, int, RemoteInfo*);
typedef int    (__stdcall *PFN_ExecuteFileW)(HWND, WCHAR*, WCHAR*);
typedef BOOL   (__stdcall *PFN_DisconnectW)(WCHAR*);

typedef struct {
    HMODULE module;
    PFN_InitW init_w;
    PFN_GetDefRootName get_root_name;
    PFN_SetDefaultParams set_default_params;
    PFN_FindFirstW find_first_w;
    PFN_FindFirst find_first;
    PFN_FindNextW find_next_w;
    PFN_FindClose find_close;
    PFN_GetFile get_file;
    PFN_GetFileW get_file_w;
    PFN_ExecuteFileW execute_w;
    PFN_DisconnectW disconnect_w;
} Plugin;

static void delete_tree(const WCHAR* path);

/*
 * An empty folder for one scenario. Process IDs are reused (quickly under Wine), so what a failed
 * earlier run left behind under the same name is removed first.
 */
static BOOL make_unique_dir(const WCHAR* tag, WCHAR* out, size_t cap) {
    WCHAR tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf_s(out, cap, L"%ls%ls_%lu", tmp, tag, GetCurrentProcessId());
    delete_tree(out);
    return CreateDirectoryW(out, NULL) != FALSE;
}

static BOOL write_file(const WCHAR* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written = 0, len = (DWORD)strlen(text);
    BOOL ok = (h != INVALID_HANDLE_VALUE) && WriteFile(h, text, len, &written, NULL) && written == len;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return ok;
}

/* Writes printf-formatted wide text as UTF-8 (how the INI files are saved) */
static BOOL write_utf8(const WCHAR* path, const WCHAR* fmt, ...) {
    static WCHAR text[16384];
    static char utf8[sizeof(text) * 3 / sizeof(WCHAR) + 1];
    va_list args;
    va_start(args, fmt);
    int n = _vsnwprintf_s(text, _countof(text), _TRUNCATE, fmt, args);
    va_end(args);
    if (n < 0) return FALSE;
    if (WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, (int)sizeof(utf8), NULL, NULL) == 0) return FALSE;
    return write_file(path, utf8);
}

/* Reads a whole file as a NUL-terminated byte string (caller frees); NULL when missing */
static char* read_text_file(const WCHAR* path) {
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

/* TRUE when the file holds exactly `text` */
static BOOL file_is(const WCHAR* path, const char* text) {
    char* data = read_text_file(path);
    BOOL same  = data && strcmp(data, text) == 0;
    free(data);
    return same;
}

/* Number of times `what` (UTF-8) occurs in the file; 0 when it is missing */
static int count_in_file(const WCHAR* path, const char* what) {
    char* data = read_text_file(path);
    int n = 0;
    for (const char* p = data; p && (p = strstr(p, what)) != NULL; p++) n++;
    free(data);
    return n;
}

/* The same for wide text, compared as UTF-8 */
static int count_in_file_w(const WCHAR* path, const WCHAR* what) {
    char utf8[1024];
    if (WideCharToMultiByte(CP_UTF8, 0, what, -1, utf8, (int)sizeof(utf8), NULL, NULL) == 0) return -1;
    return count_in_file(path, utf8);
}

/* Number of lines in a file (the fake rclone writes one per run) */
static int count_lines(const WCHAR* path) {
    return count_in_file(path, "\n");
}

/* Copies the DLL into dir (so DllMain resolves that directory as the plugin directory) and loads it */
static BOOL load_plugin_copy(const WCHAR* dir, Plugin* p) {
    WCHAR dest[MAX_PATH];
    memset(p, 0, sizeof(*p));
    swprintf_s(dest, MAX_PATH, L"%ls\\" RCLONE_WFX_FILE_NAME, dir);
    if (!CopyFileW(g_plugin_dll, dest, FALSE)) return FALSE;
    p->module = LoadLibraryW(dest);
    if (!p->module) return FALSE;
    p->init_w            = (PFN_InitW)(void*)GetProcAddress(p->module, "FsInitW");
    p->get_root_name     = (PFN_GetDefRootName)(void*)GetProcAddress(p->module, "FsGetDefRootName");
    p->set_default_params = (PFN_SetDefaultParams)(void*)GetProcAddress(p->module, "FsSetDefaultParams");
    p->find_first_w      = (PFN_FindFirstW)(void*)GetProcAddress(p->module, "FsFindFirstW");
    p->find_first        = (PFN_FindFirst)(void*)GetProcAddress(p->module, "FsFindFirst");
    p->find_next_w       = (PFN_FindNextW)(void*)GetProcAddress(p->module, "FsFindNextW");
    p->find_close        = (PFN_FindClose)(void*)GetProcAddress(p->module, "FsFindClose");
    p->get_file          = (PFN_GetFile)(void*)GetProcAddress(p->module, "FsGetFile");
    p->get_file_w        = (PFN_GetFileW)(void*)GetProcAddress(p->module, "FsGetFileW");
    p->execute_w         = (PFN_ExecuteFileW)(void*)GetProcAddress(p->module, "FsExecuteFileW");
    p->disconnect_w      = (PFN_DisconnectW)(void*)GetProcAddress(p->module, "FsDisconnectW");
    return p->init_w && p->get_root_name && p->set_default_params && p->find_first_w && p->find_first &&
           p->find_next_w && p->find_close && p->get_file && p->get_file_w && p->execute_w && p->disconnect_w;
}

static void unload_plugin_copy(Plugin* p, const WCHAR* dir) {
    WCHAR dest[MAX_PATH];
    if (p->module) FreeLibrary(p->module);
    p->module = NULL;
    swprintf_s(dest, MAX_PATH, L"%ls\\" RCLONE_WFX_FILE_NAME, dir);
    DeleteFileW(dest);
}

/* Deletes a folder with everything in it */
static void delete_tree(const WCHAR* path) {
    WCHAR pattern[MAX_PATH * 2];
    swprintf_s(pattern, _countof(pattern), L"%ls\\*", path);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            WCHAR child[MAX_PATH * 2];
            swprintf_s(child, _countof(child), L"%ls\\%ls", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_tree(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(path);
}

/* The loaded image's data directory `index`, NULL when it has none */
static const BYTE* image_directory(HMODULE m, int index, DWORD* size) {
    const BYTE* base             = (const BYTE*)m;
    const IMAGE_DOS_HEADER* dos  = (const IMAGE_DOS_HEADER*)base;
    const IMAGE_NT_HEADERS* nt   = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY d = nt->OptionalHeader.DataDirectory[index];
    *size                        = d.Size;
    return d.VirtualAddress != 0 ? base + d.VirtualAddress : NULL;
}

/* TRUE when `name` is one of the `count` names in `names` */
static BOOL name_listed(const char* name, const char* const* names, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(name, names[i]) == 0) return TRUE;
    }
    return FALSE;
}

/* Exact export surface: read-only + file extraction entry points present, write/delete/move absent */
static void test_export_surface(void) {
    HMODULE m = LoadLibraryW(g_plugin_dll);
    EXPECT_TRUE(m != NULL, "Plugin DLL loads");

    const char* required[] = {"FsInit", "FsInitW", "FsFindFirst", "FsFindFirstW", "FsFindNext",
                              "FsFindNextW", "FsFindClose", "FsGetDefRootName", "FsSetDefaultParams",
                              "FsGetFile", "FsGetFileW", "FsExecuteFile", "FsExecuteFileW",
                              "FsDisconnect", "FsDisconnectW"};
    for (size_t i = 0; i < _countof(required); ++i) {
        FARPROC fn = GetProcAddress(m, required[i]);
        g_tests_run++;
        if (!fn) {
            printf("[FAIL] test_export_surface: missing export %s\n", required[i]);
            g_tests_failed++;
        }
    }

    /*
     * Exactly these: Total Commander enables a feature as soon as its function is exported, so
     * nothing else may be (FsSetCryptCallback, FsStatusInfo, FsContent*, ...)
     */
    DWORD dir_size = 0;
    const IMAGE_EXPORT_DIRECTORY* exports =
        (const IMAGE_EXPORT_DIRECTORY*)image_directory(m, IMAGE_DIRECTORY_ENTRY_EXPORT, &dir_size);
    EXPECT_TRUE(exports != NULL && exports->NumberOfNames == _countof(required) &&
                    exports->NumberOfFunctions == _countof(required),
                "The DLL exports exactly the read-only entry points, by name only");
    const DWORD* names = (const DWORD*)((const BYTE*)m + exports->AddressOfNames);
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        const char* name = (const char*)m + names[i];
        g_tests_run++;
        if (!name_listed(name, required, _countof(required))) {
            printf("[FAIL] test_export_surface: unexpected export %s\n", name);
            g_tests_failed++;
        }
    }

    /* Imports: the system DLLs README names (and, built with MinGW, its universal CRT) */
    static const char* const allowed[] = {"KERNEL32.dll", "USER32.dll", "CRYPT32.dll"};
    const IMAGE_IMPORT_DESCRIPTOR* imports =
        (const IMAGE_IMPORT_DESCRIPTOR*)image_directory(m, IMAGE_DIRECTORY_ENTRY_IMPORT, &dir_size);
    EXPECT_TRUE(imports != NULL, "The DLL has an import table");
    for (; imports->Name != 0; ++imports) {
        const char* dll = (const char*)m + imports->Name;
        BOOL ok         = FALSE;
        for (size_t i = 0; i < _countof(allowed); ++i) ok = ok || _stricmp(dll, allowed[i]) == 0;
#ifndef _MSC_VER
        ok = ok || _strnicmp(dll, "api-ms-win-crt-", 15) == 0;
#endif
        g_tests_run++;
        if (!ok) {
            printf("[FAIL] test_export_surface: unexpected import %s\n", dll);
            g_tests_failed++;
        }
    }

    /* Modification/deletion/move functions must NOT be exported: Total Commander would call them */
    const char* forbidden[] = {"FsPutFile", "FsPutFileW", "FsDeleteFile", "FsDeleteFileW",
                               "FsMkDir", "FsMkDirW", "FsRemoveDir", "FsRemoveDirW",
                               "FsRenMovFile", "FsRenMovFileW", "FsSetAttr", "FsSetAttrW",
                               "FsSetTime", "FsSetTimeW", "json_parse", "json_free", "DllMain"};
    for (size_t i = 0; i < _countof(forbidden); ++i) {
        FARPROC fn = GetProcAddress(m, forbidden[i]);
        g_tests_run++;
        if (fn) {
            printf("[FAIL] test_export_surface: unexpected export %s\n", forbidden[i]);
            g_tests_failed++;
        }
    }

    /* Verify embedded plugin icon resource (ID 1, 5 frames: 16x16, 24x24, 32x32, 48x48, 256x256) */
    HRSRC hGroup = FindResourceW(m, MAKEINTRESOURCEW(1), (LPCWSTR)RT_GROUP_ICON);
    EXPECT_TRUE(hGroup != NULL && SizeofResource(m, hGroup) >= 6 + 5 * 14,
                "Embedded RT_GROUP_ICON #1 present with 5 icon frames");
    for (WORD id = 1; id <= 5; ++id) {
        HRSRC hIcon = FindResourceW(m, MAKEINTRESOURCEW(id), (LPCWSTR)RT_ICON);
        EXPECT_TRUE(hIcon != NULL && SizeofResource(m, hIcon) > 0, "Embedded RT_ICON frame present");
    }

    /* Verify embedded VS_VERSION_INFO resource (FileVersion, ProductName, VS_FIXEDFILEINFO signature) */
    HRSRC hVer = FindResourceW(m, MAKEINTRESOURCEW(VS_VERSION_INFO), (LPCWSTR)RT_VERSION);
    DWORD verSize = hVer ? SizeofResource(m, hVer) : 0;
    HGLOBAL hVerMem = hVer ? LoadResource(m, hVer) : NULL;
    const BYTE* verBytes = hVerMem ? (const BYTE*)LockResource(hVerMem) : NULL;
    EXPECT_TRUE(verBytes != NULL && verSize >= 92, "Embedded RT_VERSION (VS_VERSION_INFO) resource present");
    BOOL foundFixed = FALSE;
    DWORD expectedMS = ((DWORD)RCLONE_WFX_VER_MAJOR << 16) | (DWORD)RCLONE_WFX_VER_MINOR;
    DWORD expectedLS = ((DWORD)RCLONE_WFX_VER_PATCH << 16) | (DWORD)RCLONE_WFX_VER_BUILD;
    for (DWORD off = 0; verBytes && off + sizeof(VS_FIXEDFILEINFO) <= verSize; off += 4) {
        const VS_FIXEDFILEINFO* ffi = (const VS_FIXEDFILEINFO*)(verBytes + off);
        if (ffi->dwSignature == 0xFEEF04BDu) {
            foundFixed = (ffi->dwFileVersionMS == expectedMS && ffi->dwFileVersionLS == expectedLS &&
                          ffi->dwProductVersionMS == expectedMS && ffi->dwProductVersionLS == expectedLS &&
                          ffi->dwFileType == VFT_DLL);
            break;
        }
    }
    EXPECT_TRUE(foundFixed, "VS_FIXEDFILEINFO matches RCLONE_WFX_VERSION_CSV and VFT_DLL");

    /* Verify the staged pluginst.inf manifest matches Total Commander auto-install specification */
    WCHAR infType[32] = {0}, infFile[64] = {0}, infVer[32] = {0}, infDir[64] = {0};
    GetPrivateProfileStringW(L"plugininstall", L"type", L"", infType, _countof(infType), g_pluginst_inf);
    GetPrivateProfileStringW(L"plugininstall", L"file", L"", infFile, _countof(infFile), g_pluginst_inf);
    GetPrivateProfileStringW(L"plugininstall", L"version", L"", infVer, _countof(infVer), g_pluginst_inf);
    GetPrivateProfileStringW(L"plugininstall", L"defaultdir", L"", infDir, _countof(infDir), g_pluginst_inf);
    /* Checked one by one so a failure shows the value actually read (empty: no [plugininstall]) */
    EXPECT_WSTR_EQ(infType, L"wfx", "Staged pluginst.inf: type=");
    EXPECT_WSTR_EQ(infFile, L"TCRcloneBrowser.wfx", "Staged pluginst.inf: file= names the 32-bit plugin DLL");
    EXPECT_WSTR_EQ(infVer, L"" RCLONE_WFX_PRODUCT_VER, "Staged pluginst.inf: version= matches version.h");
    EXPECT_WSTR_EQ(infDir, L"TCRcloneBrowser", "Staged pluginst.inf: defaultdir=");

    FreeLibrary(m);
}

/* FsFindFirstW with a constant path (Total Commander passes a writable buffer) */
static HANDLE find_first(const Plugin* p, const WCHAR* path, WIN32_FIND_DATAW* fd) {
    WCHAR buf[MAX_PATH * 2];
    wcscpy_s(buf, _countof(buf), path);
    return p->find_first_w(buf, fd);
}

/*
 * Lists `path` into `names` ("a|b|c|", up to `cap`) and returns the number of entries, or -1 with
 * the error in *error when FsFindFirstW fails (ERROR_NO_MORE_FILES: an empty folder, 0 returned)
 */
static int list_names(const Plugin* p, const WCHAR* path, WCHAR* names, size_t cap, DWORD* error) {
    WIN32_FIND_DATAW fd;
    names[0] = L'\0';
    SetLastError(0);
    HANDLE h = find_first(p, path, &fd);
    if (error) *error = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    if (h == INVALID_HANDLE_VALUE) return error && *error == ERROR_NO_MORE_FILES ? 0 : -1;
    int n = 0;
    do {
        wcscat_s(names, cap, fd.cFileName);
        wcscat_s(names, cap, L"|");
        n++;
    } while (p->find_next_w(h, &fd));
    p->find_close(h);
    return n;
}

/* The entry `name` of the listing of `path` into *out */
static BOOL find_entry(const Plugin* p, const WCHAR* path, const WCHAR* name, WIN32_FIND_DATAW* out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = find_first(p, path, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    BOOL found = FALSE;
    do {
        if (wcscmp(fd.cFileName, name) == 0) {
            *out  = fd;
            found = TRUE;
            break;
        }
    } while (p->find_next_w(h, &fd));
    p->find_close(h);
    return found;
}

/* FsGetFileW as Total Commander calls it for an entry it listed (`item` NULL: no RemoteInfo) */
static int get_file(const Plugin* p, const WCHAR* remote, const WCHAR* local, int flags, const WIN32_FIND_DATAW* item) {
    WCHAR r[MAX_PATH * 2], l[MAX_PATH * 2];
    wcscpy_s(r, _countof(r), remote);
    wcscpy_s(l, _countof(l), local);
    RemoteInfo ri;
    if (item) {
        ri.SizeLow       = item->nFileSizeLow;
        ri.SizeHigh      = item->nFileSizeHigh;
        ri.LastWriteTime = item->ftLastWriteTime;
        ri.Attr          = (int)item->dwFileAttributes;
    }
    return p->get_file_w(r, l, flags, item ? &ri : NULL);
}

static int execute(const Plugin* p, WCHAR* remote, const WCHAR* verb) {
    WCHAR v[64];
    wcscpy_s(v, _countof(v), verb);
    return p->execute_w(NULL, remote, v);
}

/*
 * The plugin's own dialog choosing the time to show a remote as of (IDD_AS_OF in resource.h):
 * found by its caption; the time typed into it (when given), then its path, note, default button,
 * focus and "Go to folder" state read, then a button pressed. Taken over from TCResticBrowser's test.
 */
typedef struct {
    const WCHAR* caption;
    const WCHAR* time; /* NULL: as proposed */
    WORD button;       /* IDCANCEL ("Close"), 1002 ("Copy path"), 1003 ("Go to folder"), 1007 ("File
                          versions"), 1011 ("Deleted files") or 1013 ("Copy command") */
    HANDLE returned; /* Set once FsExecuteFileW returned: no dialog to wait for any more */
    WORD steps[4];               /* Pressed first, in turn ("Size" 1009, "Space" 1010), each then waiting for... */
    const WCHAR* steps_wait[4];  /* ...this text in the details (up to 15 s); cleared after each dialog */
    BOOL stuck; /* The button did not close the dialog */
    BOOL shown, found, go_enabled, versions_enabled, deleted_enabled, size_enabled, time_enabled;
    WCHAR details[8192];
    WCHAR initial[64];
    WCHAR path[MAX_PATH * 2];
    WCHAR note[640];
    WCHAR command[2048]; /* The rclone command line */
    BOOL command_enabled;
    int default_id, focus_id; /* Control IDs, 0 when unknown */
} DialogAnswer;

static DWORD WINAPI answer_dialog(LPVOID param) {
    DialogAnswer* a = (DialogAnswer*)param;
    /* As long as the call runs, however slow the machine: a dialog nobody answers would never close */
    while (WaitForSingleObject(a->returned, 10) == WAIT_TIMEOUT) {
        HWND dlg = FindWindowW(L"#32770", a->caption);
        if (dlg && IsWindowVisible(dlg)) { /* Shown once WM_INITDIALOG is done */
            Sleep(50);
            GUITHREADINFO gui = {sizeof(gui)};
            a->focus_id = GetGUIThreadInfo(GetWindowThreadProcessId(dlg, NULL), &gui) && gui.hwndFocus
                              ? GetDlgCtrlID(gui.hwndFocus) : 0;
            LRESULT def   = SendMessageW(dlg, DM_GETDEFID, 0, 0);
            a->default_id = HIWORD(def) == DC_HASDEFID ? LOWORD(def) : 0;
            GetDlgItemTextW(dlg, 1004, a->initial, _countof(a->initial));
            if (a->time) SetDlgItemTextW(dlg, 1004, a->time);
            a->found      = GetDlgItemTextW(dlg, 1001, a->path, _countof(a->path)) > 0;
            GetDlgItemTextW(dlg, 1006, a->note, _countof(a->note));
            GetDlgItemTextW(dlg, 1012, a->command, _countof(a->command));
            a->command_enabled = IsWindowEnabled(GetDlgItem(dlg, 1013));
            a->go_enabled = IsWindowEnabled(GetDlgItem(dlg, 1003));
            a->versions_enabled = IsWindowEnabled(GetDlgItem(dlg, 1007));
            a->deleted_enabled  = IsWindowEnabled(GetDlgItem(dlg, 1011));
            a->size_enabled     = IsWindowEnabled(GetDlgItem(dlg, 1009));
            a->time_enabled     = IsWindowEnabled(GetDlgItem(dlg, 1004));
            a->shown            = TRUE;
            for (int i = 0; i < 4 && a->steps[i] != 0; ++i) {
                PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(a->steps[i], BN_CLICKED), 0);
                for (DWORD w = 0; a->steps_wait[i] && w < 15000; w += 20) {
                    GetDlgItemTextW(dlg, 1008, a->details, _countof(a->details));
                    if (wcsstr(a->details, a->steps_wait[i])) break;
                    Sleep(20);
                }
            }
            GetDlgItemTextW(dlg, 1008, a->details, _countof(a->details));
            PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(a->button, BN_CLICKED), 0);
            if (WaitForSingleObject(a->returned, 20000) == WAIT_TIMEOUT) { /* Its button did not close it */
                PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
                a->stuck = TRUE; /* Fails the check instead of hanging */
            }
            return 0;
        }
    }
    return 0;
}

/*
 * A stand-in for Total Commander's main window, on the thread calling the plugin: keeps what a
 * WM_COPYDATA brought (Total Commander's "CD" request)
 */
static struct {
    ULONG_PTR kind;
    DWORD len;
    char data[4096];
    int count;
} g_copydata;

static LRESULT CALLBACK fake_total_cmd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_COPYDATA) {
        const COPYDATASTRUCT* cds = (const COPYDATASTRUCT*)lparam;
        g_copydata.kind = cds->dwData;
        g_copydata.len  = cds->cbData < sizeof(g_copydata.data) ? cds->cbData : (DWORD)sizeof(g_copydata.data);
        memcpy(g_copydata.data, cds->lpData, g_copydata.len);
        g_copydata.count++;
        return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static HWND fake_total_cmd(void) {
    static HWND window;
    if (!window) {
        WNDCLASSW wc     = {0};
        wc.lpfnWndProc   = fake_total_cmd_proc;
        wc.hInstance     = GetModuleHandleW(NULL);
        wc.lpszClassName = L"TCRcloneBrowserTestTotalCmd";
        RegisterClassW(&wc);
        window = CreateWindowW(wc.lpszClassName, L"Total Commander stand-in", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                               NULL, NULL, wc.hInstance, NULL);
    }
    return window;
}

/* Lets the calling thread's message loop run for `ms` milliseconds, as Total Commander's would */
static void pump_messages(DWORD ms) {
    ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < ms) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
}

/* Alt+Enter on `remote` from `main_win`, the dialog (if any) answered: FS_EXEC_*; -100: not answered as asked */
static int properties_with_dialog(const Plugin* p, HWND main_win, const WCHAR* remote, DialogAnswer* a) {
    static WCHAR name[MAX_PATH * 2];
    WCHAR properties[] = L"properties";
    wcscpy_s(name, _countof(name), remote);
    a->shown = a->found = a->go_enabled = a->versions_enabled = FALSE;
    a->deleted_enabled = a->size_enabled = a->time_enabled = FALSE;
    a->initial[0] = a->path[0] = a->note[0] = a->details[0] = a->command[0] = L'\0';
    a->command_enabled = FALSE;
    a->default_id = a->focus_id = 0;
    a->stuck    = FALSE;
    a->returned = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!a->returned) return -100;
    int rc   = -100;
    HANDLE t = CreateThread(NULL, 0, answer_dialog, a, 0, NULL);
    if (t) { /* Without it nobody would close the dialog */
        rc = p->execute_w(main_win, name, properties);
        SetEvent(a->returned);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
        if (a->stuck) rc = -100;
    }
    CloseHandle(a->returned);
    a->returned = NULL;
    memset(a->steps, 0, sizeof(a->steps));
    for (size_t i = 0; i < _countof(a->steps_wait); ++i) a->steps_wait[i] = NULL; /* memset: MSVC C4090 */
    return rc;
}

/* TRUE when the dialog showed `rclone --config "<dir>\plain.conf" <rest>` */
static BOOL command_is(const DialogAnswer* a, const WCHAR* dir, const WCHAR* rest) {
    WCHAR expected[1024];
    swprintf_s(expected, _countof(expected), L"rclone --config \"%ls\\plain.conf\" %ls", dir, rest);
    BOOL same = a->command_enabled && wcscmp(a->command, expected) == 0;
    if (!same) printf("  command line: %ls\n  expected:     %ls\n", a->command, expected);
    return same;
}

/* The clipboard's text into `out` ("" when it holds none); `set` non-NULL: puts that there first */
static void clipboard_text(const WCHAR* set, WCHAR* out, size_t cap) {
    out[0] = L'\0';
    BOOL open = FALSE; /* Other programs hold it for moments after each change */
    for (int i = 0; i < 250 && !open; ++i) {
        open = OpenClipboard(NULL);
        if (!open) Sleep(20);
    }
    if (!open) {
        printf("  the clipboard could not be opened (error %lu)\n", GetLastError());
        return;
    }
    if (set) {
        size_t bytes = (wcslen(set) + 1) * sizeof(WCHAR);
        HGLOBAL mem  = GlobalAlloc(GMEM_MOVEABLE, bytes);
        void* data   = mem ? GlobalLock(mem) : NULL;
        if (data) {
            memcpy(data, set, bytes);
            GlobalUnlock(mem);
            if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
        } else if (mem) {
            GlobalFree(mem);
        }
    }
    HANDLE clip       = GetClipboardData(CF_UNICODETEXT);
    const WCHAR* text = clip ? (const WCHAR*)GlobalLock(clip) : NULL;
    if (text) {
        wcsncpy_s(out, cap, text, _TRUNCATE);
        GlobalUnlock(clip);
    }
    CloseClipboard();
}

/* The path Total Commander was asked to go to (UTF-8 after a BOM, then "\r"), as UTF-16 */
static BOOL copydata_path(WCHAR* out, size_t cap) {
    out[0] = L'\0';
    if (g_copydata.kind != ('C' + 256 * 'D') || g_copydata.len < 8 || memcmp(g_copydata.data, "\xEF\xBB\xBF", 3) != 0) {
        return FALSE;
    }
    const char* end = memchr(g_copydata.data + 3, '\r', g_copydata.len - 3);
    if (!end || memcmp(end, "\r\0S\0", 4) != 0 || end + 4 != g_copydata.data + g_copydata.len) return FALSE;
    int n = MultiByteToWideChar(CP_UTF8, 0, g_copydata.data + 3, (int)(end - g_copydata.data - 3), out, (int)cap - 1);
    if (n <= 0) return FALSE;
    out[n] = L'\0';
    return TRUE;
}

/* Scenario A: TCRcloneBrowser.ini sits next to the DLL (no per-user INI) */
static void test_primary_ini_next_to_dll(void) {
    WCHAR dir[MAX_PATH], ini[MAX_PATH], conf[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"rclone_dll_primary", dir, MAX_PATH), "Create plugin directory");
    swprintf_s(ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", dir);
    swprintf_s(conf, MAX_PATH, L"%ls\\a.conf", dir);
    EXPECT_TRUE(write_file(conf, ""), "Write a configuration file");
    EXPECT_TRUE(write_file(ini, "[Configs]\r\nAlpha=a.conf\r\nBeta=a.conf\r\n"), "Write INI");

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy with every entry point");

    char root_name[64] = {0};
    p.get_root_name(root_name, (int)sizeof(root_name));
    EXPECT_TRUE(strcmp(root_name, "TCRcloneBrowser") == 0, "Default root name");
    char tiny[5] = {'x', 'x', 'x', 'x', 'x'};
    p.get_root_name(tiny, (int)sizeof(tiny));
    EXPECT_TRUE(strcmp(tiny, "TCRc") == 0, "Root name truncated and terminated for small buffers");

    EXPECT_TRUE(p.init_w(1, NULL, NULL, NULL) == 0, "FsInitW returns 0");

    WIN32_FIND_DATAW fd;
    HANDLE h = find_first(&p, L"\\", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Root enumeration starts");
    EXPECT_WSTR_EQ(fd.cFileName, L"Alpha", "First alias, no forget entry while no password is cached");
    EXPECT_TRUE((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, "Alias is a directory");
    EXPECT_TRUE(p.find_next_w(h, &fd), "Second alias available");
    EXPECT_WSTR_EQ(fd.cFileName, L"Beta", "Second alias");
    EXPECT_TRUE(p.find_next_w(h, &fd) && wcscmp(fd.cFileName, L"Alpha.rclone-config.url") == 0 &&
                    (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && p.find_next_w(h, &fd) &&
                    wcscmp(fd.cFileName, L"Beta.rclone-config.url") == 0,
                "Then a shortcut to each configuration file");
    EXPECT_TRUE(!p.find_next_w(h, &fd), "End of list");
    EXPECT_TRUE(p.find_close(h) == 0, "FsFindClose returns 0");

    /* Two simultaneous enumerations (both panels) keep independent state */
    WIN32_FIND_DATAW fd2;
    HANDLE h1 = find_first(&p, L"\\", &fd);
    HANDLE h2 = find_first(&p, L"\\", &fd2);
    EXPECT_TRUE(h1 != INVALID_HANDLE_VALUE && h2 != INVALID_HANDLE_VALUE && h1 != h2, "Two live handles");
    EXPECT_TRUE(p.find_next_w(h1, &fd), "Advance first handle");
    EXPECT_WSTR_EQ(fd.cFileName, L"Beta", "First handle advanced");
    EXPECT_TRUE(p.find_next_w(h2, &fd2), "Advance second handle");
    EXPECT_WSTR_EQ(fd2.cFileName, L"Beta", "Second handle independent");
    p.find_close(h1);
    p.find_close(h2);

    /* Unknown alias and the ANSI stub fail cleanly instead of crashing */
    SetLastError(0);
    EXPECT_TRUE(find_first(&p, L"\\NoSuchAlias", &fd) == INVALID_HANDLE_VALUE, "Unknown alias refused");
    EXPECT_TRUE(GetLastError() == ERROR_PATH_NOT_FOUND, "Unknown alias sets ERROR_PATH_NOT_FOUND");
    WIN32_FIND_DATAA fda;
    char root_a[] = "\\";
    EXPECT_TRUE(p.find_first(root_a, &fda) == INVALID_HANDLE_VALUE, "ANSI stub refuses to enumerate");
    EXPECT_TRUE(p.find_close(INVALID_HANDLE_VALUE) == 0 && p.find_close(NULL) == 0, "FsFindClose tolerates invalid handles");

    unload_plugin_copy(&p, dir);
    DeleteFileW(ini);
    DeleteFileW(conf);
    RemoveDirectoryW(dir);
}

/* %APPDATA%\GHISLER of this test run (set up in main, so the developer's own INI is never read) */
static WCHAR g_user_dir[MAX_PATH];

/*
 * Scenario B: the INI in Total Commander's settings folder (DefaultIniName from FsSetDefaultParams)
 * wins over the per-user %APPDATA%\GHISLER\TCRcloneBrowser.ini, which wins over the INI next to the
 * DLL; no INI is ever auto-created, and without one the root holds the default "DefaultConfig" folder.
 */
static void test_user_ini_overrides_plugin_ini(void) {
    WCHAR dir[MAX_PATH], plug_ini[MAX_PATH], user_ini[MAX_PATH], tc_dir[MAX_PATH], tc_ini[MAX_PATH], conf[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"rclone_dll_userini", dir, MAX_PATH) &&
                make_unique_dir(L"rclone_dll_tcconfig", tc_dir, MAX_PATH), "Create directories");
    swprintf_s(plug_ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", dir);
    swprintf_s(user_ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", g_user_dir);
    swprintf_s(tc_ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", tc_dir);
    swprintf_s(conf, MAX_PATH, L"%ls\\x.conf", dir);
    EXPECT_TRUE(write_file(conf, ""), "Write a configuration file");
    DeleteFileW(plug_ini);
    DeleteFileW(user_ini);

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy");

    /* Total Commander's settings folder elsewhere than %APPDATA%\GHISLER, e.g. a portable install */
    DefaultParams dps;
    memset(&dps, 0, sizeof(dps));
    dps.size = (int)sizeof(dps);
    WideCharToMultiByte(CP_ACP, 0, tc_dir, -1, dps.DefaultIniName, (int)sizeof(dps.DefaultIniName), NULL, NULL);
    strcat_s(dps.DefaultIniName, sizeof(dps.DefaultIniName), "\\wincmd.ini");
    p.init_w(1, NULL, NULL, NULL);
    p.set_default_params(&dps);

    WCHAR names[512];
    EXPECT_TRUE(list_names(&p, L"\\", names, _countof(names), NULL) == 1 && wcscmp(names, L"DefaultConfig|") == 0,
                "No INI in any of the three folders -> the one folder of rclone's own configuration file");
    EXPECT_TRUE(GetFileAttributesW(plug_ini) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(user_ini) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(tc_ini) == INVALID_FILE_ATTRIBUTES,
                "No INI file is auto-created on disk");

    /* An INI next to the DLL is used while there is no per-user one */
    EXPECT_TRUE(write_file(plug_ini, "[Configs]\r\nShipped=x.conf\r\n"), "Write plugin-directory INI");
    EXPECT_TRUE(list_names(&p, L"\\", names, _countof(names), NULL) == 2 && wcscmp(names, L"Shipped|Shipped.rclone-config.url|") == 0,
                "Alias from the plugin-directory INI");

    /* A per-user INI appearing later takes over in full on the next listing, without a reload */
    EXPECT_TRUE(write_file(user_ini, "[Configs]\r\nPersonal=x.conf\r\n"), "Write per-user INI");
    EXPECT_TRUE(list_names(&p, L"\\", names, _countof(names), NULL) == 2 && wcscmp(names, L"Personal|Personal.rclone-config.url|") == 0,
                "Alias from the per-user INI; the plugin-directory INI is not merged in");

    /* An INI next to wincmd.ini takes over from both, also without a reload */
    EXPECT_TRUE(write_file(tc_ini, "[Configs]\r\nFromDefaultIniName=x.conf\r\n"), "Write INI next to wincmd.ini");
    EXPECT_TRUE(list_names(&p, L"\\", names, _countof(names), NULL) == 2 &&
                    wcscmp(names, L"FromDefaultIniName|FromDefaultIniName.rclone-config.url|") == 0,
                "Alias from the INI next to wincmd.ini; the per-user INI is not merged in");
    EXPECT_TRUE(DeleteFileW(tc_ini), "Remove the INI next to wincmd.ini");

    /* RootName from the active INI is what the installer gets from FsGetDefRootName */
    char root_name[64] = {0};
    p.get_root_name(root_name, (int)sizeof(root_name));
    EXPECT_TRUE(strcmp(root_name, "TCRcloneBrowser") == 0, "Default root name without RootName");
    EXPECT_TRUE(write_file(user_ini, "[Settings]\r\nRootName=My Clouds\r\n[Configs]\r\nPersonal=x.conf\r\n"),
                "Write per-user INI with RootName");
    p.get_root_name(root_name, (int)sizeof(root_name));
    EXPECT_TRUE(strcmp(root_name, "My Clouds") == 0, "Configured RootName reported by FsGetDefRootName");

    unload_plugin_copy(&p, dir);
    DeleteFileW(user_ini);
    DeleteFileW(plug_ini);
    DeleteFileW(tc_ini);
    DeleteFileW(conf);
    RemoveDirectoryW(dir);
    RemoveDirectoryW(tc_dir);
}

/* ------------------------------------------------------------------------------------------ */
/* Total Commander's callbacks                                                                */
/* ------------------------------------------------------------------------------------------ */

#define FIXTURE_PASSWORD L"p@ss \"w0rd\" ü %PATH% 日本"

static const WCHAR* g_e2e_password  = FIXTURE_PASSWORD; /* What a correct answer to the prompt is */
static int   g_e2e_pwd_prompts      = 0;
static int   g_e2e_msg_dialogs      = 0;
static int   g_e2e_error_logs       = 0;
static BOOL  g_e2e_force_abort      = FALSE;
static BOOL  g_e2e_abort_after_start = FALSE; /* abort once the transfer reports progress above 0 % */
static int   g_e2e_pwd_mode         = 0; /* 0 = wrong once then correct, 1 = always correct, 2 = always wrong,
                                           3 = user submits an empty password, 4 = user cancels the dialog,
                                           5 = correct password with a trailing space once, then correct */
static WCHAR g_e2e_last_prompt[512] = {0};
static WCHAR g_e2e_last_title[512]  = {0};
static WCHAR g_e2e_last_msg[4096]   = {0};
static volatile LONG g_e2e_mt_failures = 0;

static void reset_callbacks(int pwd_mode) {
    g_e2e_pwd_mode       = pwd_mode;
    g_e2e_pwd_prompts    = 0;
    g_e2e_msg_dialogs    = 0;
    g_e2e_error_logs     = 0;
    g_e2e_force_abort    = FALSE;
    g_e2e_abort_after_start = FALSE;
    g_e2e_last_prompt[0] = L'\0';
    g_e2e_last_title[0]  = L'\0';
    g_e2e_last_msg[0]    = L'\0';
}

static int __stdcall e2e_progress_proc(int PluginNr, WCHAR* SourceName, WCHAR* TargetName, int PercentDone) {
    (void)PluginNr;
    (void)SourceName;
    (void)TargetName;
    if (g_e2e_abort_after_start && PercentDone > 0) return 1;
    return g_e2e_force_abort ? 1 : 0;
}

/*
 * Everything the plugin logged through LogProc other than important errors, one "<MsgType>:<text>"
 * line each. LogProc is also called from the thread pool, hence the lock.
 */
static WCHAR   g_e2e_conn_log[1 << 16];
static SRWLOCK g_e2e_conn_log_lock = SRWLOCK_INIT;

static void __stdcall e2e_log_proc(int PluginNr, int MsgType, WCHAR* LogString) {
    (void)PluginNr;
    if (MsgType == MSGTYPE_IMPORTANTERROR && LogString) {
        g_e2e_error_logs++;
    } else if (LogString) {
        WCHAR line[1100];
        _snwprintf_s(line, _countof(line), _TRUNCATE, L"%d:%ls\n", MsgType, LogString);
        AcquireSRWLockExclusive(&g_e2e_conn_log_lock);
        if (wcslen(g_e2e_conn_log) + wcslen(line) < _countof(g_e2e_conn_log)) {
            wcscat_s(g_e2e_conn_log, _countof(g_e2e_conn_log), line);
        }
        ReleaseSRWLockExclusive(&g_e2e_conn_log_lock);
    }
}

/* Number of times `text` occurs in what LogProc received */
static int conn_log_count(const WCHAR* text) {
    int n = 0;
    AcquireSRWLockShared(&g_e2e_conn_log_lock);
    for (const WCHAR* p = g_e2e_conn_log; (p = wcsstr(p, text)) != NULL; p++) n++;
    ReleaseSRWLockShared(&g_e2e_conn_log_lock);
    return n;
}

static BOOL __stdcall e2e_request_proc(int PluginNr, int RequestType, WCHAR* CustomTitle, WCHAR* CustomText,
                                       WCHAR* ReturnedText, int maxlen) {
    (void)PluginNr;
    if (RequestType == RT_Password) {
        g_e2e_pwd_prompts++;
        wcsncpy_s(g_e2e_last_title, _countof(g_e2e_last_title), CustomTitle ? CustomTitle : L"", _TRUNCATE);
        wcsncpy_s(g_e2e_last_prompt, _countof(g_e2e_last_prompt), CustomText ? CustomText : L"", _TRUNCATE);
        if (g_e2e_pwd_mode == 3) {
            ReturnedText[0] = L'\0';
            return TRUE;
        }
        if (g_e2e_pwd_mode == 4) return FALSE;
        if (g_e2e_pwd_mode == 5 && g_e2e_pwd_prompts == 1) {
            _snwprintf_s(ReturnedText, (size_t)maxlen, _TRUNCATE, L"%ls ", g_e2e_password);
            return TRUE;
        }
        if ((g_e2e_pwd_mode == 0 && g_e2e_pwd_prompts == 1) || g_e2e_pwd_mode == 2) {
            wcsncpy_s(ReturnedText, (size_t)maxlen, g_e2e_pwd_mode == 2 ? L"always_wrong" : L"wrong_first_attempt",
                      _TRUNCATE);
            return TRUE;
        }
        wcsncpy_s(ReturnedText, (size_t)maxlen, g_e2e_password, _TRUNCATE);
        return TRUE;
    }
    if (RequestType == RT_MsgOK) {
        g_e2e_msg_dialogs++;
        wcsncpy_s(g_e2e_last_msg, _countof(g_e2e_last_msg), CustomText ? CustomText : L"", _TRUNCATE);
        return TRUE;
    }
    return FALSE;
}

static void init_with_callbacks(const Plugin* p) {
    p->init_w(7, (void*)e2e_progress_proc, (void*)e2e_log_proc, (void*)e2e_request_proc);
}

/* TRUE when the root starts with the forget entry (named `expected_name`, when given) */
static BOOL root_has_forget_entry(const Plugin* p, const WCHAR* expected_name) {
    WIN32_FIND_DATAW fd;
    HANDLE h = find_first(p, L"\\", &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    BOOL has = wcsncmp(fd.cFileName, L"\U0001F5D1", 2) == 0;
    BOOL matches = !expected_name || (has && wcscmp(fd.cFileName, expected_name) == 0);
    p->find_close(h);
    return expected_name ? matches : has;
}

/* Worker for the concurrency scenario: lists one folder a few times and counts failures */
typedef struct {
    const Plugin* plugin;
    const WCHAR*  path;
    int expected;
} MtJob;

static DWORD WINAPI mt_list_worker(LPVOID param) {
    const MtJob* job = (const MtJob*)param;
    for (int i = 0; i < 3; ++i) {
        WCHAR names[2048];
        if (list_names(job->plugin, job->path, names, _countof(names), NULL) != job->expected) {
            InterlockedIncrement(&g_e2e_mt_failures);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* The plugin with the fake rclone                                                            */
/* ------------------------------------------------------------------------------------------ */

typedef struct {
    WCHAR dir[MAX_PATH];
    WCHAR ini[MAX_PATH];
    WCHAR plugin_log[MAX_PATH];
    WCHAR rclone_log[MAX_PATH]; /* One line per fake rclone run (FAKE_RCLONE_LOG) */
    WCHAR local[MAX_PATH];      /* A copy target */
    Plugin p;
} FakeSetup;

/* The INI of the fake scenarios; `settings` goes into [Settings] */
static BOOL write_fake_ini(const FakeSetup* s, const WCHAR* settings) {
    return write_utf8(s->ini,
                      L"[Settings]\r\nRclonePath=%ls\r\n%ls\r\n"
                      L"[Logging]\r\nLogPath=%ls\r\n"
                      L"[Configs]\r\nPlain=plain.conf\r\nEnc=enc.conf\r\nPwCmd=enc.conf\r\n"
                      L"BadSetting=plain.conf\r\n"
                      L"[Config: PwCmd]\r\nPasswordCommand=pw.cmd\r\nServerModTime=x*, FK\r\n"
                      L"ConnectTimeoutSeconds=7\r\nLowLevelRetries=0\r\n"
                      L"[Config: Enc]\r\nServerModTime=*\r\nNoModTime=fk\r\nVersionAt=fk\r\n"
                      L"[Config: BadSetting]\r\nPasswordCommand=%%TCRB_E2E_UNSET%%\r\n",
                      g_fake_rclone, settings, s->plugin_log);
}

static BOOL fake_setup(FakeSetup* s, const WCHAR* tag) {
    memset(s, 0, sizeof(*s));
    if (!make_unique_dir(tag, s->dir, MAX_PATH)) return FALSE;
    swprintf_s(s->ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", s->dir);
    swprintf_s(s->plugin_log, MAX_PATH, L"%ls\\plugin.log", s->dir);
    swprintf_s(s->rclone_log, MAX_PATH, L"%ls\\rclone-runs.log", s->dir);
    swprintf_s(s->local, MAX_PATH, L"%ls\\copy.txt", s->dir);
    WCHAR path[MAX_PATH];
    static const WCHAR* const files[] = {L"plain.conf", L"enc.conf", L"pw.cmd"};
    for (size_t i = 0; i < _countof(files); ++i) {
        swprintf_s(path, MAX_PATH, L"%ls\\%ls", s->dir, files[i]);
        if (!write_file(path, "")) return FALSE;
    }
    SetEnvironmentVariableW(L"TCRB_E2E_UNSET", NULL);
    if (!write_fake_ini(s, L"")) return FALSE;
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", s->rclone_log);
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);
    if (!load_plugin_copy(s->dir, &s->p)) return FALSE;
    reset_callbacks(1);
    init_with_callbacks(&s->p);
    return TRUE;
}

static void fake_teardown(FakeSetup* s) {
    unload_plugin_copy(&s->p, s->dir);
    SetEnvironmentVariableW(L"FAKE_RCLONE_LOG", NULL);
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);
    delete_tree(s->dir);
}

/* TRUE when `lnk` is an internet shortcut to the file `path` (of the characters test paths have) */
static BOOL shortcut_leads_to(const WCHAR* lnk, const WCHAR* path) {
    static const char prefix[] = "[InternetShortcut]\r\nURL=file:///";
    static const char digits[] = "0123456789ABCDEF";
    char expected[MAX_PATH * 9 + 64], utf8[MAX_PATH * 3] = {0};
    int bytes = WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, (int)sizeof(utf8), NULL, NULL); /* With the NUL */
    if (bytes <= 1) return FALSE;
    memcpy(expected, prefix, sizeof(prefix) - 1);
    size_t n = sizeof(prefix) - 1;
    for (int i = 0; i < bytes - 1; ++i) {
        if (n + 6 > sizeof(expected)) return FALSE; /* Room for "%XX" and "\r\n" with its NUL */
        unsigned char c = (unsigned char)utf8[i];
        if (c == ' ' || c == '#' || c >= 0x80) {
            expected[n++] = '%';
            expected[n++] = digits[c >> 4];
            expected[n++] = digits[c & 15];
        } else {
            expected[n++] = c == '\\' ? '/' : (char)c;
        }
    }
    if (n + 3 > sizeof(expected)) return FALSE;
    memcpy(expected + n, "\r\n", 3);
    return count_in_file(lnk, expected) == 1;
}

/* The URL of [InternetShortcut.W], which Windows reads first, decoded from its UTF-7 */
static BOOL shortcut_utf7(const WCHAR* lnk, WCHAR* out, size_t cap) {
    char text[4096] = "";
    FILE* f         = NULL;
    out[0]          = L'\0';
    if (_wfopen_s(&f, lnk, L"rb") != 0 || !f) return FALSE;
    text[fread(text, 1, sizeof(text) - 1, f)] = '\0';
    fclose(f);
    static const char section[] = "\r\n[InternetShortcut.W]\r\nURL=";
    const char* url             = strstr(text, section);
    if (!url) return FALSE;
    url += sizeof(section) - 1;
    int n = MultiByteToWideChar(CP_UTF7, 0, url, (int)strcspn(url, "\r\n"), out, (int)cap - 1);
    out[n > 0 ? n : 0] = L'\0';
    return n > 0;
}

/* "<alias>.rclone-config.url" at the root: a shortcut to the configuration file, written without rclone */
static void fake_config_links(FakeSetup* s) {
    const Plugin* p = &s->p;
    WCHAR lnk[MAX_PATH], conf[MAX_PATH], wide[MAX_PATH * 3], names[2048], properties[] = L"properties", root[MAX_PATH];
    swprintf_s(lnk, _countof(lnk), L"%ls\\Enc \u010d.rclone-config.url", s->dir);
    swprintf_s(conf, _countof(conf), L"%ls\\enc.conf", s->dir);
    int runs = count_lines(s->rclone_log);
    EXPECT_TRUE(get_file(p, L"\\Enc.rclone-config.url", lnk, 0, NULL) == FS_FILE_OK && shortcut_leads_to(lnk, conf),
                "A shortcut copied: it leads to the configuration file");
    EXPECT_TRUE(get_file(p, L"\\Enc.rclone-config.url", lnk, 0, NULL) == FS_FILE_EXISTS &&
                    get_file(p, L"\\Enc.rclone-config.url", lnk, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK,
                "...over an existing file only when told to");
    EXPECT_TRUE(get_file(p, L"\\Enc", s->local, 0, NULL) == FS_FILE_NOTFOUND &&
                    get_file(p, L"\\Nothing.rclone-config.url", s->local, 0, NULL) == FS_FILE_NOTFOUND &&
                    get_file(p, L"\\.rclone-config.url", s->local, 0, NULL) == FS_FILE_NOTFOUND,
                "A configuration itself is no file, and others have no shortcut");
    EXPECT_TRUE(count_lines(s->rclone_log) == runs, "...rclone is not run");
    reset_callbacks(1);
    wcscpy_s(root, _countof(root), L"\\Enc.rclone-config.url");
    EXPECT_TRUE(p->execute_w(NULL, root, properties) == FS_EXEC_OK && g_e2e_msg_dialogs == 1 &&
                    wcsstr(g_e2e_last_msg, conf) != NULL,
                "Alt+Enter on it: the configuration's file");
    DeleteFileW(lnk);

    /* No shortcut to a file that is not there; an alias of the shortcut's name is that alias */
    EXPECT_TRUE(write_utf8(s->ini, L"[Settings]\r\nRclonePath=%ls\r\n[Configs]\r\nGone=gone.conf\r\nA=plain.conf\r\n"
                                   L"A.rclone-config.url=enc.conf\r\n", g_fake_rclone) &&
                    list_names(p, L"\\", names, _countof(names), NULL) == 4 &&
                    wcscmp(names, L"Gone|A|A.rclone-config.url|A.rclone-config.url.rclone-config.url|") == 0,
                "No shortcut to a missing file, nor under the name of a configuration");
    WCHAR appdata[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"APPDATA", appdata, _countof(appdata));
    swprintf_s(conf, _countof(conf), L"%ls\\rclone", s->dir);
    CreateDirectoryW(conf, NULL);
    wcscat_s(conf, _countof(conf), L"\\rclone.conf");
    EXPECT_TRUE(write_file(conf, "") && SetEnvironmentVariableW(L"APPDATA", s->dir), "rclone's own configuration file");
    EXPECT_TRUE(list_names(p, L"\\", names, _countof(names), NULL) == 4 &&
                    get_file(p, L"\\Gone.rclone-config.url", lnk, 0, NULL) == FS_FILE_NOTFOUND,
                "...which is not taken for the missing one");
    EXPECT_TRUE(write_utf8(s->ini, L"[Settings]\r\nRclonePath=%ls\r\n", g_fake_rclone) &&
                    list_names(p, L"\\", names, _countof(names), NULL) == 2 &&
                    wcscmp(names, L"DefaultConfig|DefaultConfig.rclone-config.url|") == 0 &&
                    get_file(p, L"\\DefaultConfig.rclone-config.url", lnk, 0, NULL) == FS_FILE_OK &&
                    shortcut_leads_to(lnk, conf),
                "...but has its shortcut when no configuration is set");
    swprintf_s(conf, _countof(conf), L"%ls\\\u010d #1.conf", s->dir);
    EXPECT_TRUE(write_file(conf, "") &&
                    write_utf8(s->ini, L"[Settings]\r\nRclonePath=%ls\r\n[Configs]\r\nA=%ls\r\n", g_fake_rclone, conf) &&
                    get_file(p, L"\\A.rclone-config.url", lnk, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    shortcut_leads_to(lnk, conf) && shortcut_utf7(lnk, wide, _countof(wide)) &&
                    wcsncmp(wide, L"file:///", 8) == 0 && wcsstr(wide, L"/\u010d%20%231.conf") != NULL,
                "A path with other characters: percent-encoded, and in UTF-7 for Windows");
    EXPECT_TRUE(conf[0] != L'\\' && write_utf8(s->ini, L"[Settings]\r\nRclonePath=%ls\r\n[Configs]\r\nA=\\\\?\\%ls\r\n",
                                               g_fake_rclone, conf) &&
                    get_file(p, L"\\A.rclone-config.url", lnk, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    shortcut_leads_to(lnk, conf),
                "...also written with \\\\?\\");
    WIN32_FIND_DATAW item;
    WIN32_FILE_ATTRIBUTE_DATA attr;
    EXPECT_TRUE(find_entry(p, L"\\", L"A.rclone-config.url", &item) &&
                    GetFileAttributesExW(lnk, GetFileExInfoStandard, &attr) && item.nFileSizeLow == attr.nFileSizeLow,
                "...listed with its size");
    DeleteFileW(lnk);
    DeleteFileW(conf);
    SetEnvironmentVariableW(L"APPDATA", appdata);
    EXPECT_TRUE(write_fake_ini(s, L""), "The INI restored");
    reset_callbacks(1);
}

/* remotes.csv in a configuration's folder: from the masked settings, whatever they hold */
static void fake_remotes_csv(FakeSetup* s) {
    const Plugin* p = &s->p;
    WCHAR path[] = L"\\Plain\\remotes.csv";
    EXPECT_TRUE(write_fake_ini(s, L"CsvSeparator=;"), "The separator set");
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    count_in_file(s->rclone_log, "|config|redacted\n") == 1 &&
                    count_in_file(s->rclone_log, "|--|") == 0,
                "remotes.csv: one run of rclone, connecting to nothing");
    static const char* const rows[] = {
        "\xEF\xBB\xBFname;type;leads to;storage type;provider;path;rclone command\r\n",
        "\ndemo;s3;;s3;Ceph;demo:;\"rclone --config ",
        "lsl \"\"demo:\"\" --s3-versions --max-depth 1\"\r\n",
        "\nbucket;alias;demo:demo-bucket;s3;Ceph;bucket:;\"rclone ",
        "lsl \"\"bucket:\"\" --s3-versions --max-depth 1\"\r\n",
        "\nsecret;crypt;bucket:enc;s3;Ceph;secret:;\"rclone ",
        "lsl \"\"secret:\"\" --s3-versions --max-depth 1\"\r\n",
        "\nwith options;alias;demo:;s3;Ceph;with options:;",
        "\nfly;alias;:s3:;s3;;fly:;",
        "\nfolder;alias;C:/data;local;;folder:;",
        "\nloop;alias;loop:;",
        "\ncloud;webdav;;webdav;nextcloud;cloud:;",
    };
    for (size_t i = 0; i < _countof(rows); ++i) EXPECT_TRUE(count_in_file(s->local, rows[i]) == 1, rows[i]);
    EXPECT_TRUE(count_in_file(s->local, "HUSH") == 0 && count_in_file(s->local, "XXX") == 0,
                "...nothing else of the settings, above all no key in a connection string");
    reset_callbacks(1);
    EXPECT_TRUE(execute(p, path, L"properties") == FS_EXEC_OK && g_e2e_msg_dialogs == 1 &&
                    wcsstr(g_e2e_last_msg, L"Not on the remote") != NULL,
                "Alt+Enter on it: what it is");
    EXPECT_TRUE(DeleteFileW(s->local) && write_fake_ini(s, L""), "The INI restored");
    reset_callbacks(1);
}

/* Listing and copying from an unencrypted configuration */
static void fake_browse_and_copy(FakeSetup* s) {
    const Plugin* p = &s->p;
    WCHAR names[2048];
    DWORD error = 0;
    reset_callbacks(1);

    EXPECT_TRUE(list_names(p, L"\\", names, _countof(names), NULL) == 8 &&
                    wcscmp(names, L"Plain|Enc|PwCmd|BadSetting|Plain.rclone-config.url|Enc.rclone-config.url|PwCmd.rclone-config.url|BadSetting.rclone-config.url|") == 0,
                "The configurations, in the INI's order, then a shortcut to the file of each");
    fake_config_links(s);
    fake_remotes_csv(s);
    EXPECT_TRUE(list_names(p, L"\\Plain", names, _countof(names), &error) == 4 &&
                    wcscmp(names, L"fk|My Drive|čeština|remotes.csv|") == 0,
                "The remotes from the file; one from the environment and an unusable name left out");
    EXPECT_TRUE(g_e2e_pwd_prompts == 0 && g_e2e_msg_dialogs == 0, "No prompt, no message");
    EXPECT_TRUE(conn_log_count(L"1:CONNECT \\") == 1, "The connection is announced once");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    wcscmp(names, L"dir|a.txt|empty.txt|doc|日本 \"q\".txt|") == 0,
                "A folder of a remote");
    WIN32_FIND_DATAW item;
    EXPECT_TRUE(find_entry(p, L"\\Plain\\fk\\dir", L"a.txt", &item) && item.nFileSizeLow == 5 &&
                    (item.dwFileAttributes & FILE_ATTRIBUTE_READONLY),
                "A file, read-only");
    EXPECT_TRUE(find_entry(p, L"\\Plain", L"fk", &item) && item.ftLastWriteTime.dwHighDateTime == 0xFFFFFFFF &&
                    item.ftLastWriteTime.dwLowDateTime == 0xFFFFFFFE,
                "A remote is a folder without a date");

    /* Copying a file just listed takes its kind from the listing: `cat` only, no `lsjson --stat` */
    find_entry(p, L"\\Plain\\fk\\dir", L"a.txt", &item);
    int runs = count_lines(s->rclone_log), stats = count_in_file(s->rclone_log, "--stat");
    DeleteFileW(s->local);
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir\\a.txt", s->local, 0, &item) == FS_FILE_OK && file_is(s->local, "hello"),
                "F5 of a listed file");
    EXPECT_TRUE(count_lines(s->rclone_log) == runs + 1 && count_in_file(s->rclone_log, "--stat") == stats,
                "One rclone run (cat): the listing said it is a file");
    WIN32_FILE_ATTRIBUTE_DATA attr;
    SYSTEMTIME st;
    EXPECT_TRUE(GetFileAttributesExW(s->local, GetFileExInfoStandard, &attr) &&
                    FileTimeToSystemTime(&attr.ftLastWriteTime, &st) && st.wYear == 2026 && st.wMonth == 12 &&
                    st.wDay == 20 && st.wHour == 8 && st.wMinute == 30 && st.wMilliseconds == 500,
                "The copy has the remote file's time");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir\\a.txt", s->local, 0, &item) == FS_FILE_EXISTS,
                "An existing target is reported first, as Total Commander expects");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir\\empty.txt", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, ""),
                "Overwritten when Total Commander asks for it");

    /* Without a listing the kind comes from `lsjson --stat` */
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\ok", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "hello") && count_in_file(s->rclone_log, "--stat") == stats + 1,
                "A file not listed before is checked with lsjson --stat");

    /* A folder is never copied as a file: `rclone cat` of a folder would write all its files into one */
    DeleteFileW(s->local);
    WIN32_FIND_DATAW folder;
    EXPECT_TRUE(find_entry(p, L"\\Plain\\fk\\dir", L"dir", &folder), "A folder entry");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir\\dir", s->local, 0, &folder) == FS_FILE_NOTSUPPORTED,
                "A folder entry is no file");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir", s->local, 0, NULL) == FS_FILE_NOTFOUND &&
                    GetFileAttributesW(s->local) == INVALID_FILE_ATTRIBUTES,
                "A folder that rclone stats as one is not copied");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk", s->local, 0, NULL) == FS_FILE_NOTFOUND, "A remote is no file");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\dir\\a.txt", s->local, FS_COPYFLAGS_MOVE, NULL) == FS_FILE_NOTSUPPORTED &&
                    get_file(p, L"\\Plain\\fk\\dir\\a.txt", s->local, FS_COPYFLAGS_RESUME, NULL) == FS_FILE_NOTSUPPORTED,
                "Move and resume are refused: the plugin never changes a remote");
    WCHAR stream[MAX_PATH];
    swprintf_s(stream, MAX_PATH, L"%ls\\a:b", s->dir);
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\ok", stream, 0, NULL) == FS_FILE_WRITEERROR,
                "A remote name Windows reads as a stream is not written");

    /* rclone lists a file given as the path as the file itself */
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\file", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND,
                "A file is no folder");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\list-file", names, _countof(names), NULL) == 1 &&
                    wcscmp(names, L"list-file|") == 0,
                "A folder holding a file of its own name is one");

    /* A folder entered again is shown from memory; one listed twice in a row (Ctrl+R) is read again */
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5,
                "A folder listed, then refreshed");
    runs            = count_lines(s->rclone_log);
    int from_memory = conn_log_count(L"shown from memory");
    EXPECT_TRUE(list_names(p, L"\\Plain", names, _countof(names), NULL) == 4 && count_lines(s->rclone_log) == runs + 1,
                "Up to the remotes");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    wcscmp(names, L"dir|a.txt|empty.txt|doc|日本 \"q\".txt|") == 0 &&
                    count_lines(s->rclone_log) == runs + 1 && conn_log_count(L"shown from memory") == from_memory + 1,
                "Back in: the same listing from memory, rclone not run");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    count_lines(s->rclone_log) == runs + 2,
                "Ctrl+R (the same folder again): read by rclone");
    EXPECT_TRUE(write_fake_ini(s, L"ListingCacheSeconds=0"), "Turn the listing cache off");
    runs = count_lines(s->rclone_log);
    EXPECT_TRUE(list_names(p, L"\\Plain", names, _countof(names), NULL) == 4 &&
                    list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    count_lines(s->rclone_log) == runs + 2,
                "ListingCacheSeconds=0: every folder read by rclone");
    EXPECT_TRUE(write_fake_ini(s, L""), "Listing cache back on");

    /* Failures */
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\missing", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 0,
                "A missing folder: ERROR_PATH_NOT_FOUND, no message");
    EXPECT_TRUE(list_names(p, L"\\Plain\\nosuch", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 0,
                "A remote not in the file");
    runs = count_lines(s->rclone_log);
    EXPECT_TRUE(list_names(p, L"\\Plain\\:local", names, _countof(names), &error) == -1 &&
                    error == ERROR_INVALID_NAME && list_names(p, L"\\Plain\\f,x=y", names, _countof(names), &error) == -1 &&
                    count_lines(s->rclone_log) == runs,
                "On-the-fly remotes and connection strings never reach rclone");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\fail", names, _countof(names), &error) == -1 && error == ERROR_GEN_FAILURE &&
                    g_e2e_msg_dialogs == 1 && g_e2e_error_logs == 1 &&
                    wcscmp(g_e2e_last_msg, L"[Plain] Failed to cat: permission denied") == 0,
                "rclone's error is shown with the configuration's alias, and logged as an important error");
    EXPECT_TRUE(write_file(s->local, "keep"), "A target to keep");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\partial", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_READERROR &&
                    file_is(s->local, "keep"),
                "A copy rclone fails keeps the old target");
    g_e2e_abort_after_start = TRUE;
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\slow", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_USERABORT &&
                    file_is(s->local, "keep"),
                "ESC during a copy keeps the old target");
    g_e2e_abort_after_start = FALSE;

    /* An unusable setting is reported before rclone is started at all */
    reset_callbacks(1);
    runs = count_lines(s->rclone_log);
    EXPECT_TRUE(list_names(p, L"\\BadSetting", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED &&
                    g_e2e_msg_dialogs == 1 && wcsstr(g_e2e_last_msg, L"PasswordCommand=%TCRB_E2E_UNSET%") &&
                    wcsstr(g_e2e_last_msg, L"not set") && count_lines(s->rclone_log) == runs,
                "A PasswordCommand naming an unset variable is shown, rclone is not run");

    /* Verbs */
    WCHAR remote[MAX_PATH];
    wcscpy_s(remote, MAX_PATH, L"\\Plain\\fk\\dir\\a.txt");
    EXPECT_TRUE(execute(p, remote, L"open") == FS_EXEC_YOURSELF, "Enter on a file: Total Commander copies and opens it");
    EXPECT_TRUE(execute(p, remote, L"MODE I") == FS_EXEC_OK && execute(p, remote, L"chmod 777") == FS_EXEC_ERROR,
                "The transfer mode is accepted; other commands are not");
    reset_callbacks(1);
    wcscpy_s(remote, MAX_PATH, L"\\PwCmd");
    EXPECT_TRUE(execute(p, remote, L"properties") == FS_EXEC_OK && g_e2e_msg_dialogs == 1 &&
                    wcsstr(g_e2e_last_msg, L"rclone configuration 'PwCmd'") && wcsstr(g_e2e_last_msg, L"enc.conf") &&
                    wcsstr(g_e2e_last_msg, L"from the command ") && wcsstr(g_e2e_last_msg, L"pw.cmd\""),
                "Alt+Enter on a configuration names its file and how its password is given");

    /* Several panels and threads at once */
    g_e2e_mt_failures = 0;
    MtJob job = {p, L"\\Plain\\fk\\dir", 5};
    HANDLE threads[4];
    for (int i = 0; i < 4; ++i) threads[i] = CreateThread(NULL, 0, mt_list_worker, &job, 0, NULL);
    WaitForMultipleObjects(4, threads, TRUE, 60000);
    for (int i = 0; i < 4; ++i) CloseHandle(threads[i]);
    EXPECT_TRUE(g_e2e_mt_failures == 0, "Four threads listing at once");
}

/* An encrypted configuration: the prompt, the remembered password and forgetting it */
static void fake_encrypted(FakeSetup* s) {
    const Plugin* p = &s->p;
    WCHAR names[2048], remote[MAX_PATH];
    DWORD error = 0;
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", FIXTURE_PASSWORD);

    reset_callbacks(0);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4, "Listed after the right password");
    EXPECT_TRUE(g_e2e_pwd_prompts == 2 && g_e2e_msg_dialogs == 0, "Asked twice: the first answer was wrong");
    EXPECT_WSTR_EQ(g_e2e_last_title, L"Enc - rclone config password", "The alias is in the dialog's title");
    EXPECT_TRUE(wcsncmp(g_e2e_last_prompt, L"Wrong password.", 15) == 0, "The second prompt says the first was wrong");
    EXPECT_TRUE(root_has_forget_entry(p, L"\U0001F5D1 Forget 1 Password"), "The root offers to forget it");
    EXPECT_TRUE(conn_log_count(L"[Enc] Password accepted") == 1 && conn_log_count(L"[Enc] Password refused by rclone") == 1,
                "The connection log says what happened");
    reset_callbacks(2);
    EXPECT_TRUE(list_names(p, L"\\Enc\\fk\\dir", names, _countof(names), NULL) == 5 && g_e2e_pwd_prompts == 0,
                "Remembered: no prompt");
    EXPECT_TRUE(get_file(p, L"\\Enc\\fk\\dir\\a.txt", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "hello") && g_e2e_pwd_prompts == 0,
                "A copy uses it too");
    wcscpy_s(remote, MAX_PATH, L"\\Enc");
    reset_callbacks(1);
    EXPECT_TRUE(execute(p, remote, L"properties") == FS_EXEC_OK && wcsstr(g_e2e_last_msg, L"entered, remembered"),
                "Alt+Enter tells that a password is remembered");

    /* The forget entry */
    wcscpy_s(remote, MAX_PATH, L"\\\U0001F5D1 Forget 1 Password");
    reset_callbacks(1);
    EXPECT_TRUE(execute(p, remote, L"open") == FS_EXEC_SYMLINK && wcscmp(remote, L"\\") == 0 &&
                    wcscmp(g_e2e_last_msg, L"Forgot 1 remembered configuration password.") == 0,
                "Enter on the forget entry forgets and goes back to the root");
    EXPECT_TRUE(!root_has_forget_entry(p, NULL), "No forget entry afterwards");
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4 && g_e2e_pwd_prompts == 1,
                "Asked again after forgetting");

    /* A trailing space is pointed out */
    wcscpy_s(remote, MAX_PATH, L"\\\U0001F5D1 Forget 1 Password");
    execute(p, remote, L"open");
    reset_callbacks(5);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4 && g_e2e_pwd_prompts == 2 &&
                    wcsstr(g_e2e_last_prompt, L"ends with a space"),
                "A refused password with a trailing space: the retry prompt says so");

    /* Cancel and an empty answer */
    wcscpy_s(remote, MAX_PATH, L"\\\U0001F5D1 Forget 1 Password");
    execute(p, remote, L"open");
    reset_callbacks(4);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), &error) == -1 && error == ERROR_CANCELLED &&
                    g_e2e_pwd_prompts == 1 && g_e2e_msg_dialogs == 0,
                "Cancelling the prompt cancels the listing, without a message");
    reset_callbacks(3);
    EXPECT_TRUE(get_file(p, L"\\Enc\\fk\\ok", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_USERABORT &&
                    g_e2e_pwd_prompts == 1,
                "An empty password cancels a copy");

    /* Always wrong: three attempts, then rclone's message */
    reset_callbacks(2);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED &&
                    g_e2e_pwd_prompts == 3 && g_e2e_msg_dialogs == 1 && wcsstr(g_e2e_last_msg, L"[Enc] ") &&
                    wcsstr(g_e2e_last_msg, L"unable to decrypt configuration"),
                "Three wrong passwords: refused with rclone's message");
    EXPECT_TRUE(!root_has_forget_entry(p, NULL), "A refused password is not remembered");

    /* A remembered password that stops working is forgotten */
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4, "Remembered again");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", L"changed elsewhere");
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED &&
                    g_e2e_pwd_prompts == 3 &&
                    conn_log_count(L"[Enc] The remembered password was refused by rclone and forgotten") == 1,
                "The configuration's password changed: the remembered one is forgotten and asked for");
    EXPECT_TRUE(!root_has_forget_entry(p, NULL), "Nothing remembered");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", FIXTURE_PASSWORD);

    /* PasswordCommand: rclone runs it; the plugin never asks */
    reset_callbacks(2);
    EXPECT_TRUE(list_names(p, L"\\PwCmd", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED &&
                    g_e2e_pwd_prompts == 0,
                "PasswordCommand: never a prompt (the fake rclone does not run the command)");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);
    WCHAR expected[MAX_PATH * 2];
    swprintf_s(expected, _countof(expected), L"[-][\"%ls\\pw.cmd\"][-][-]", s->dir);
    char expected_a[MAX_PATH * 3];
    WideCharToMultiByte(CP_ACP, 0, expected, -1, expected_a, (int)sizeof(expected_a), NULL, NULL);
    EXPECT_TRUE(get_file(p, L"\\PwCmd\\fk\\env", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, expected_a),
                "rclone gets the command, quoted, in RCLONE_PASSWORD_COMMAND and no password");
    int with_server_time = count_in_file(s->rclone_log, "--use-server-modtime");
    EXPECT_TRUE(with_server_time >= 1 && count_in_file(s->rclone_log, "--use-server-modtime|--contimeout|7s|--low-level-retries|0|cat|--|fk:env") == 1,
                "[Config: PwCmd] ServerModTime=x*, FK: runs of remote fk get --use-server-modtime");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    list_names(p, L"\\Plain\\fk\\dir", names, _countof(names), NULL) == 5 &&
                    count_in_file(s->rclone_log, "--use-server-modtime") == with_server_time,
                "Other aliases do not");
    EXPECT_TRUE(count_in_file(s->rclone_log, "--contimeout|7s|--low-level-retries|0|cat|--|fk:env") == 1,
                "[Config: PwCmd] ConnectTimeoutSeconds and LowLevelRetries reach rclone");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|lsjson|--no-modtime|--no-mimetype|--|fk:") >= 1 &&
                    count_in_file(s->rclone_log, "--use-server-modtime|lsjson|--no-modtime") == 0,
                "[Config: Enc] NoModTime=fk wins over ServerModTime=*");

    /* Disconnect forgets everything */
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", FIXTURE_PASSWORD);
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4 && root_has_forget_entry(p, NULL),
                "Remembered once more");
    WCHAR root[] = L"\\";
    EXPECT_TRUE(s->p.disconnect_w(root) && conn_log_count(L"2:DISCONNECT \\") == 1 && !root_has_forget_entry(p, NULL),
                "Disconnect forgets the password and closes the connection");
    EXPECT_TRUE(s->p.disconnect_w(root) && conn_log_count(L"2:DISCONNECT \\") == 1, "A second Disconnect does nothing");

    /* PasswordTimeoutSeconds */
    EXPECT_TRUE(write_fake_ini(s, L"PasswordTimeoutSeconds=1"), "A one-second password timeout");
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Enc", names, _countof(names), NULL) == 4 && root_has_forget_entry(p, NULL),
                "Remembered");
    Sleep(2500);
    EXPECT_TRUE(!root_has_forget_entry(p, NULL), "Forgotten after the timeout");
    EXPECT_TRUE(write_fake_ini(s, L""), "Back to the default INI");
    SetEnvironmentVariableW(L"FAKE_RCLONE_PASSWORD", NULL);

    /* The diagnostic log never holds a password */
    EXPECT_TRUE(count_in_file(s->plugin_log, "characters entered") > 0, "The log records the prompts");
    EXPECT_TRUE(count_in_file_w(s->plugin_log, FIXTURE_PASSWORD) == 0 && count_in_file(s->plugin_log, "w0rd") == 0 &&
                    count_in_file(s->plugin_log, "always_wrong") == 0 &&
                    count_in_file(s->plugin_log, "wrong_first_attempt") == 0 &&
                    count_in_file(s->plugin_log, "changed elsewhere") == 0 &&
                    count_in_file(s->plugin_log, "not it") == 0,
                "No password, right or wrong, typed or from a file, is in the log");
    EXPECT_TRUE(count_in_file(s->rclone_log, "w0rd") == 0, "Nor on rclone's command line");
}

/*
 * A remote as of an earlier time: "<remote> [YYYY-MM-DD HH.MM.SS]" lists with --s3-version-at and
 * --b2-version-at (UTC), offered by VersionAt or for remotes of type s3 and b2; Alt+Enter chooses
 * the time in the plugin's dialog, which reads (and never sets) an S3 bucket's versioning
 */
/* " +HHMM" (`sep` 0) or " +HH:MM" (`sep` ':'): the local zone at the local time `local` */
static void local_zone(const SYSTEMTIME* local, char sep, WCHAR* out, size_t cap) {
    SYSTEMTIME utc = {0};
    FILETIME lf = {0, 0}, uf = {0, 0};
    TzSpecificLocalTimeToSystemTime(NULL, local, &utc);
    SystemTimeToFileTime(local, &lf);
    SystemTimeToFileTime(&utc, &uf);
    LONGLONG minutes = ((LONGLONG)(((ULONGLONG)lf.dwHighDateTime << 32) | lf.dwLowDateTime) -
                        (LONGLONG)(((ULONGLONG)uf.dwHighDateTime << 32) | uf.dwLowDateTime)) / 600000000LL;
    LONGLONG a = minutes < 0 ? -minutes : minutes;
    if (sep) {
        swprintf_s(out, cap, L" %c%02d:%02d", minutes < 0 ? L'-' : L'+', (int)(a / 60), (int)(a % 60));
    } else {
        swprintf_s(out, cap, L" %c%02d%02d", minutes < 0 ? L'-' : L'+', (int)(a / 60), (int)(a % 60));
    }
}

/* The label of the UTC time `utc` in local time: "YYYY-MM-DD HH.MM.SS.mmm +HHMM" (`typed`: ':') */
static void local_label(const SYSTEMTIME* utc, BOOL typed, BOOL ms, WCHAR* out, size_t cap) {
    SYSTEMTIME local = {0};
    WCHAR zone[16], fraction[8] = L"";
    SystemTimeToTzSpecificLocalTime(NULL, utc, &local);
    local.wMilliseconds = utc->wMilliseconds;
    local_zone(&local, typed ? ':' : 0, zone, _countof(zone));
    if (ms) swprintf_s(fraction, _countof(fraction), L".%03u", local.wMilliseconds);
    swprintf_s(out, cap, typed ? L"%04u-%02u-%02u %02u:%02u:%02u%ls%ls" : L"%04u-%02u-%02u %02u.%02u.%02u%ls%ls",
               local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond, fraction, zone);
}

/* An alias of an S3 remote is treated as S3; what it leads to is asked once, with `backend features` */
static void fake_alias(FakeSetup* s) {
    const Plugin* p = &s->p;
    static DialogAnswer answer;
    WCHAR names[2048], root[] = L"\\";
    static const char asked[] = "|backend|features|--|fk:\n";
    memset(&answer, 0, sizeof(answer));
    answer.caption = L"fk properties";
    answer.button  = IDCANCEL;
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"alias");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_BEHIND", L":s3{abcde}");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    reset_callbacks(1);
    int runs = count_in_file(s->rclone_log, asked);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers", names, _countof(names), NULL) == 2 &&
                    list_names(p, L"\\Plain\\fk\\vers\\report.docx\\", names, _countof(names), NULL) == 4 &&
                    wcsstr(names, L"(deleted) report.docx"),
                "Through an alias of an S3 remote: a file's versions, with the deletion marker");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\vers", names, _countof(names), NULL) >= 1 &&
                    wcsstr(names, L"gone.txt|"),
                "...the deleted files");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\vers", &answer) == FS_EXEC_OK && answer.time_enabled &&
                    answer.deleted_enabled && wcsstr(answer.note, L"Bucket 'demo-bucket' keeps earlier versions") &&
                    command_is(&answer, s->dir, L"lsl \"fk:vers\" --s3-versions --max-depth 1"),
                "...as of a time; the note names the bucket the alias starts in, not the folder");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|backend|versioning|--|fk:\n") == 1,
                "...whose versioning is read, nothing after the path");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Remote fk, an alias of a remote of type s3\r\n") &&
                    wcsstr(answer.note, L"Bucket 'demo-bucket'"),
                "...also at its root");
    EXPECT_TRUE(count_in_file(s->rclone_log, asked) == runs + 1, "What the alias leads to is asked once");

    SetEnvironmentVariableW(L"FAKE_RCLONE_F_BEHIND", L"My Drive");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK && !answer.time_enabled &&
                    wcsstr(answer.details, L"Remote fk, an alias of My Drive, of type drive\r\n"),
                "An alias of a configured remote of another type: not offered as of a time");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_BEHIND", NULL);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir", &answer) == FS_EXEC_OK && !answer.time_enabled &&
                    wcsstr(answer.note, L"'alias'"),
                "An alias rclone cannot open: shown, without versions");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");

    /* Which service a remote uses, from its settings: the one value, if it is a plain word */
    static const struct {
        const WCHAR *type, *line;
    } services[] = {{L"s3", L"Remote fk, of type s3, provider Ceph\r\n"},
                    {L"webdav", L"Remote fk, of type webdav\r\n"}, /* The fake's vendor has a quote in it */
                    {L"local", L"Remote fk, of type local\r\n"}};
    int redacted = count_in_file(s->rclone_log, "|config|redacted|--|fk\n");
    for (size_t i = 0; i < _countof(services); ++i) {
        SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", services[i].type);
        EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK &&
                        wcsstr(answer.details, services[i].line) && !wcsstr(answer.details, L"XXX"),
                    "The type of a remote, and its provider where there is such a setting");
        EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    }
    EXPECT_TRUE(count_in_file(s->rclone_log, "|config|redacted|--|fk\n") == redacted + 2,
                "...asked only for types that have one");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
}

/* A crypt remote over S3 is treated as S3; what it stores on comes from the masked settings, once */
static void fake_crypt(FakeSetup* s) {
    const Plugin* p = &s->p;
    static DialogAnswer answer;
    WCHAR names[2048], root[] = L"\\";
    memset(&answer, 0, sizeof(answer));
    answer.caption = L"fk properties";
    answer.button  = IDCANCEL;
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"crypt");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_STORE", L"bucket:enc"); /* An alias of demo:demo-bucket */
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    reset_callbacks(1);
    int runs     = count_in_file(s->rclone_log, "|config|redacted\n");
    int asked    = count_in_file(s->rclone_log, "|backend|versioning|--|demo:demo-bucket\n");
    int asked_fk = count_in_file(s->rclone_log, "|backend|versioning|--|fk:");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers", names, _countof(names), NULL) == 2 &&
                    list_names(p, L"\\Plain\\fk\\vers\\report.docx\\", names, _countof(names), NULL) == 4 &&
                    wcsstr(names, L"(deleted) report.docx"),
                "Through a crypt remote over S3: a file's versions, with the deletion marker");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\vers", names, _countof(names), NULL) >= 1 &&
                    wcsstr(names, L"gone.txt|"),
                "...the deleted files");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\vers", &answer) == FS_EXEC_OK && answer.time_enabled &&
                    answer.versions_enabled && answer.deleted_enabled &&
                    wcsstr(answer.note, L"Bucket 'demo-bucket' keeps earlier versions") &&
                    command_is(&answer, s->dir, L"lsl \"fk:vers\" --s3-versions --max-depth 1"),
                "...as of a time; the note names the bucket it stores in");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|backend|versioning|--|demo:demo-bucket\n") == asked + 1 &&
                    count_in_file(s->rclone_log, "|backend|versioning|--|fk:") == asked_fk,
                "...whose versioning is read there: crypt has no such command");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|config|redacted\n") == runs + 1, "...what it stores on is read once");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Remote fk, of type crypt, stored on demo, of type s3, provider Ceph\r\n"),
                "The properties of a crypt remote tell what it stores on");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\vers\\report.docx", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"(No hashes: a crypt remote has none.)"),
                "...and that its files have no hashes");

    static const struct {
        const WCHAR *store, *note, *line;
        BOOL offered;
    } cases[] = {
        {L"demo:plain/enc", L"Bucket 'plain' keeps no earlier versions", L", stored on demo, of type s3", FALSE},
        {L"demo:", L"does not know in which bucket", L", stored on demo, of type s3", TRUE},
        {L"demo,secret_access_key=HUSH:plain", L"does not know in which bucket", L", stored on demo, of type s3", TRUE},
        {L":s3,secret_access_key=HUSH:plain", L"does not know in which bucket", L", stored on a remote of type s3\r\n", TRUE},
        {L"cloud:dir", L"is of type 'crypt'", L"Remote fk, of type crypt\r\n", FALSE},
        {L"C:/data", L"is of type 'crypt'", L"Remote fk, of type crypt\r\n", FALSE},
        {L"fail", L"is of type 'crypt'", L"Remote fk, of type crypt\r\n", FALSE},
    };
    for (size_t i = 0; i < _countof(cases); ++i) {
        SetEnvironmentVariableW(L"FAKE_RCLONE_F_STORE", cases[i].store);
        EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
        EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK &&
                        answer.time_enabled == cases[i].offered && answer.versions_enabled == cases[i].offered &&
                        wcsstr(answer.note, cases[i].note) && wcsstr(answer.details, cases[i].line) &&
                        !wcsstr(answer.note, L"HUSH") && !wcsstr(answer.details, L"HUSH"),
                    "A crypt remote elsewhere, or in a bucket not known or without versioning");
    }
    EXPECT_TRUE(count_in_file(s->rclone_log, "VERSIONING SET") == 0, "Versioning was never set");

    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"alias");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_BEHIND", L"cr");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_STORE", L"demo:demo-bucket/enc");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK && answer.time_enabled &&
                    wcsstr(answer.note, L"Bucket 'demo-bucket' keeps earlier versions") &&
                    wcsstr(answer.details, L"an alias of cr, of type crypt, stored on demo, of type s3, provider Ceph\r\n"),
                "An alias of a crypt remote over S3");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_BEHIND", NULL);
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_STORE", NULL);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
}

/* The rclone command line at the bottom of the properties dialog (a remote of type local) */
static void fake_command_line(FakeSetup* s) {
    const Plugin* p = &s->p;
    static DialogAnswer answer;
    static WCHAR clip[2048];
    memset(&answer, 0, sizeof(answer));
    answer.caption = L"fk properties";
    answer.button  = 1013;
    clipboard_text(L"before", clip, _countof(clip));
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir", &answer) == FS_EXEC_OK &&
                    command_is(&answer, s->dir, L"lsl \"fk:dir\" --max-depth 1"),
                "The command listing a folder of a remote without versions");
    clipboard_text(NULL, clip, _countof(clip));
    EXPECT_TRUE(wcscmp(clip, answer.command) == 0, "...Copy command puts it on the clipboard");

    answer.button = IDCANCEL;
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk", &answer) == FS_EXEC_OK &&
                    command_is(&answer, s->dir, L"lsl \"fk:\" --max-depth 1"),
                "...of the remote itself");
    static const WCHAR* const unsafe[] = {L"\\Plain\\fk\\$(calc).txt", L"\\Plain\\fk\\%PATH%",
                                          L"\\Plain\\fk\\a`b", L"\\Plain\\fk\\a\u201D b",
                                          L"\\Plain\\fk\\a\u202E b"};
    for (size_t i = 0; i < _countof(unsafe); ++i) {
        EXPECT_TRUE(properties_with_dialog(p, NULL, unsafe[i], &answer) == FS_EXEC_OK && answer.shown &&
                        !answer.command_enabled && wcsncmp(answer.command, L"Not shown: ", 11) == 0,
                    "No command for a name a shell would interpret");
    }

    /* The configuration file rclone finds by itself is not named, unless RCLONE_CONFIG redirects it */
    WCHAR appdata[MAX_PATH] = {0}, path[MAX_PATH], expected[1024];
    GetEnvironmentVariableW(L"APPDATA", appdata, _countof(appdata));
    swprintf_s(path, _countof(path), L"%ls\\rclone", s->dir);
    CreateDirectoryW(path, NULL);
    wcscat_s(path, _countof(path), L"\\rclone.conf");
    EXPECT_TRUE(write_file(path, "") &&
                    write_utf8(s->ini, L"[Settings]\r\nRclonePath=%ls\r\n[Configs]\r\nPlain=%ls\r\n", g_fake_rclone,
                               path),
                "A configuration at rclone's usual place");
    SetEnvironmentVariableW(L"APPDATA", s->dir);
    SetEnvironmentVariableW(L"RCLONE_CONFIG", NULL);
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir", &answer) == FS_EXEC_OK &&
                    wcscmp(answer.command, L"rclone lsl \"fk:dir\" --max-depth 1") == 0,
                "...is not named in the command");
    SetEnvironmentVariableW(L"RCLONE_CONFIG", L"C:\\other.conf");
    swprintf_s(expected, _countof(expected), L"rclone --config \"%ls\" lsl \"fk:dir\" --max-depth 1", path);
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir", &answer) == FS_EXEC_OK &&
                    wcscmp(answer.command, expected) == 0,
                "...but is when RCLONE_CONFIG names another");
    SetEnvironmentVariableW(L"RCLONE_CONFIG", NULL);
    SetEnvironmentVariableW(L"APPDATA", appdata);
    EXPECT_TRUE(write_fake_ini(s, L""), "The INI restored");
}

/*
 * The folder of a file's versions ("<file>\"), with the fake's folder "vers" of an S3 remote:
 * rclone's versioned names shown as "<label> <file>", copied as of their time
 */
static void fake_versions(FakeSetup* s, HWND total_cmd) {
    const Plugin* p = &s->p;
    static WCHAR names[2048], expected[MAX_PATH * 2], got[MAX_PATH * 2], path[MAX_PATH * 2];
    static DialogAnswer answer;
    WCHAR root[] = L"\\", newer[64], older[64], typed[64], folder_label[64], marker[64], before_marker[64];
    DWORD error = 0;
    SYSTEMTIME newer_utc = {2026, 12, 2, 1, 12, 0, 0, 250}, older_utc = {2026, 7, 3, 1, 9, 0, 0, 0};
    SYSTEMTIME marker_utc = {2026, 11, 5, 20, 0, 0, 0, 0}, before_marker_utc = {2026, 11, 4, 19, 23, 59, 59, 999};
    local_label(&marker_utc, FALSE, TRUE, marker, _countof(marker));
    local_label(&before_marker_utc, TRUE, TRUE, before_marker, _countof(before_marker));
    local_label(&newer_utc, FALSE, TRUE, newer, _countof(newer));
    local_label(&older_utc, FALSE, TRUE, older, _countof(older));
    local_label(&newer_utc, TRUE, TRUE, typed, _countof(typed));
    local_label(&newer_utc, FALSE, TRUE, folder_label, _countof(folder_label));
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types and listings dropped");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"s3");
    reset_callbacks(1);

    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers", names, _countof(names), NULL) == 2, "A folder of an S3 remote");
    int runs = count_lines(s->rclone_log);
    swprintf_s(expected, _countof(expected), L"latest report.docx|%ls report.docx|%ls report.docx|%ls (deleted) report.docx|",
               newer, older, marker);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers\\report.docx\\", names, _countof(names), NULL) == 4 &&
                    wcscmp(names, expected) == 0,
                "A file's path with '\\': its versions, named by the time they were stored, to the millisecond, and "
                "when it was deleted (and stored again)");
    EXPECT_TRUE(count_lines(s->rclone_log) == runs + 3 && count_in_file(s->rclone_log, "|listremotes|") >= 1 &&
                    count_in_file(s->rclone_log, "|--use-server-modtime|--s3-versions|--b2-versions|lsjson|--no-mimetype|"
                                                 "--|fk:vers\n") == 1 &&
                    count_in_file(s->rclone_log, "|--use-server-modtime|--s3-versions|--b2-versions|--s3-version-deleted|"
                                                 "lsjson|--no-mimetype|--|fk:vers\n") == 1 &&
                    count_in_file(s->rclone_log, "fk:vers/report.docx") == 0,
                "...the remote's type, then lsjson --s3-versions of the folder without and with deletion markers (the "
                "file known from its listing)");
    WIN32_FIND_DATAW item;
    swprintf_s(path, _countof(path), L"\\Plain\\fk\\vers\\report.docx\\%ls report.docx", newer);
    EXPECT_TRUE(find_entry(p, L"\\Plain\\fk\\vers\\report.docx", wcsrchr(path, L'\\') + 1, &item) &&
                    item.nFileSizeLow == 4,
                "...with its size");
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, &item) == FS_FILE_OK &&
                    file_is(s->local, "2026-12-01T12:00:00.250999999Z"),
                "A version copied: the file as of the end of the version's millisecond");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|--s3-version-at|2026-12-01T12:00:00.250999999Z|--b2-version-at|"
                                             "2026-12-01T12:00:00.250999999Z|cat|--|fk:vers/report.docx\n") == 1,
                "...rclone cat of the file with --s3-version-at");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\vers\\report.docx\\latest report.docx", s->local,
                         FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "now"),
                "The latest version: the file as it is");

    /* Without the listings: rclone tells that the path is a file, and a version's folder is one */
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Listings dropped");
    reset_callbacks(1);
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "2026-12-01T12:00:00.250999999Z") &&
                    count_in_file(s->rclone_log, "|lsjson|--stat|--no-mimetype|--|fk:vers/report.docx\n") >= 1,
                "A version not listed lately: copied once its file is known to be one");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers\\other.txt", names, _countof(names), NULL) == 3 &&
                    wcsncmp(names, L"2026-06-01 ", 11) == 0 && wcsstr(names, L"|latest other.txt|") != NULL &&
                    wcsstr(names, L"(deleted)") == NULL,
                "A file's versions listed without the folder's listing; an empty version is no deletion");

    /* Alt+Enter: on a file "File versions", on a version its time */
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers", names, _countof(names), NULL) == 2, "The folder listed");
    g_copydata.count = 0;
    answer.caption   = L"fk properties";
    answer.time      = NULL;
    answer.button    = 1007;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\vers\\report.docx", &answer) == FS_EXEC_OK &&
                    answer.found && answer.versions_enabled,
                "Alt+Enter on a file of an S3 remote: File versions offered");
    EXPECT_TRUE(command_is(&answer, s->dir, L"lsl \"fk:vers/report.docx\""), "...and the rclone command listing it");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk\\vers\\report.docx\\") == 0,
                "...going to the folder of its versions");
    answer.button = IDCANCEL;
    swprintf_s(path, _countof(path), L"\\Plain\\fk [2026-12-01 12.00.00]\\vers\\report.docx");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, path, &answer) == FS_EXEC_OK && answer.versions_enabled,
                "...also from a folder as of a time (a file deleted since)");
    answer.button = 1007;
    g_copydata.count = 0;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, path, &answer) == FS_EXEC_OK, "File versions there");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk [versions]\\vers\\report.docx\\") == 0,
                "...where the path cannot be a folder of that name, as its folder was not listed");
    answer.button = IDCANCEL;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\vers", &answer) == FS_EXEC_OK && answer.found &&
                    answer.versions_enabled,
                "On a folder: File versions too");
    EXPECT_TRUE(command_is(&answer, s->dir, L"lsl \"fk:vers\" --s3-versions --max-depth 1"),
                "...the command lists the earlier versions too");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers\\report.docx", names, _countof(names), NULL) == 4,
                "The versions listed");
    swprintf_s(path, _countof(path), L"\\Plain\\fk\\vers\\report.docx\\%ls report.docx", newer);
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, path, &answer) == FS_EXEC_OK && answer.found &&
                    !answer.versions_enabled && wcscmp(answer.initial, typed) == 0,
                "Alt+Enter on a version: its time proposed, to the millisecond and with the zone");
    EXPECT_TRUE(command_is(&answer, s->dir,
                           L"lsl \"fk:vers/report.docx\" --s3-version-at 2026-12-01T12:00:00.250999999Z"),
                "...the command lists the file as of the version's time");
    swprintf_s(expected, _countof(expected), L"\\\\\\TCRcloneBrowser\\Plain\\fk [%ls]\\vers\\", folder_label);
    EXPECT_TRUE(wcscmp(answer.path, expected) == 0, "...the file's folder as of then");
    EXPECT_TRUE(list_names(p, expected + wcslen(L"\\\\\\TCRcloneBrowser"), names, _countof(names), NULL) == 2 &&
                    count_in_file(s->rclone_log, "|--s3-version-at|2026-12-01T12:00:00.250999999Z|--b2-version-at|"
                                                 "2026-12-01T12:00:00.250999999Z|lsjson|--no-mimetype|--|fk:vers\n") == 1,
                "...which lists with the version's time");

    /* A deletion marker: no data to copy; Alt+Enter proposes the moment before */
    reset_callbacks(1);
    swprintf_s(path, _countof(path), L"\\Plain\\fk\\vers\\report.docx\\%ls (deleted) report.docx", marker);
    int cats = count_in_file(s->rclone_log, "|cat|");
    WIN32_FILE_ATTRIBUTE_DATA empty;
    EXPECT_TRUE(find_entry(p, L"\\Plain\\fk\\vers\\report.docx", wcsrchr(path, L'\\') + 1, &item) &&
                    get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK && g_e2e_msg_dialogs == 0 &&
                    GetFileAttributesExW(s->local, GetFileExInfoStandard, &empty) && empty.nFileSizeLow == 0 &&
                    CompareFileTime(&empty.ftLastWriteTime, &item.ftLastWriteTime) == 0 &&
                    count_in_file(s->rclone_log, "|cat|") == cats,
                "A deletion marker is copied as an empty file, dated when the file was deleted");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, path, &answer) == FS_EXEC_OK && answer.found &&
                    wcscmp(answer.initial, before_marker) == 0 &&
                    wcsstr(answer.details, L"Deletion marker: the file was deleted at ") != NULL,
                "Alt+Enter on it: the moment before the deletion proposed");
    EXPECT_TRUE(wcsstr(answer.command, L"lsl \"fk:vers/report.docx\" --s3-version-at 2026-") != NULL,
                "...and used in the command");

    /* The details of a file of an S3 remote: hashes too */
    int details_runs = count_in_file(s->rclone_log, "|lsjson|--stat|--metadata|--hash|--|fk:vers/report.docx\n");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\vers\\report.docx", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Hash md5: 5d41402abc4b2a76b9719d911017c592\r\n") &&
                    wcsstr(answer.details, L"Storage class: STANDARD\r\n") &&
                    wcsstr(answer.details, L"  x-amz-meta-note: line1?line2?gnp.exe\r\n"),
                "The details of a file of an S3 remote: its hash, storage class and metadata, made safe to show");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|lsjson|--stat|--metadata|--hash|--|fk:vers/report.docx\n") ==
                    details_runs + 1,
                "...lsjson --stat --metadata --hash");
    swprintf_s(path, _countof(path), L"\\Plain\\fk\\vers\\report.docx\\%ls report.docx", newer);
    static const char version_details[] = "|--s3-version-at|2026-12-01T12:00:00.250999999Z|--b2-version-at|"
                                          "2026-12-01T12:00:00.250999999Z|lsjson|--stat|--metadata|--hash|--|"
                                          "fk:vers/report.docx\n";
    details_runs = count_in_file(s->rclone_log, version_details);
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, path, &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Version stored at ") == answer.details &&
                    count_in_file(s->rclone_log, version_details) == details_runs + 1,
                "...of a version: the file as of the version's time");

    /*
     * rclone lists folders by any version below them: those holding nothing then, or nothing
     * deleted, are left out
     */
    int below = count_in_file(s->rclone_log, "|lsjson|-R|");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\folders", names, _countof(names), NULL) == 5 &&
                    count_in_file(s->rclone_log, "|lsjson|-R|") == below,
                "The folder as it is: as rclone lists it, nothing asked below it");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\folders\\empty", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "abc"),
                "A file listed after a folder of the same name (S3) is copied, not refused as a folder");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\folders\\live", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_NOTFOUND,
                "...while a folder alone still is");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\folders", names, _countof(names), NULL) == 3 &&
                    wcscmp(names, L"live|marked|empty|") == 0,
                "As of a time: without the folders that held nothing; a file of such a name stays");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|lsjson|-R|--no-modtime|--no-mimetype|--|fk:folders\n") == 1,
                "...told by one recursive listing");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\folders", names, _countof(names), NULL) == 1 &&
                    wcscmp(names, L"gone|") == 0,
                "Deleted files: only the folders that hold some");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|--s3-versions|--b2-versions|lsjson|-R|--no-modtime|--no-mimetype|--|"
                                             "fk:folders\n") == 1,
                "...told by the versions below");
    ULONGLONG started = GetTickCount64();
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\folders-slow", names, _countof(names), NULL) == 5 &&
                    GetTickCount64() - started < 15000,
                "All are shown when it takes too long");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\folders-fail", names, _countof(names), NULL) == 5,
                "...or fails");
    below = count_in_file(s->rclone_log, "|lsjson|-R|");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]", names, _countof(names), NULL) == 5 &&
                    count_in_file(s->rclone_log, "|lsjson|-R|") == below,
                "The buckets at the root of the remote are all shown, and not read");

    /* S3 can hold a file and a folder of one name; rclone given that path takes the file while there is one */
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\clash\\both", names, _countof(names), NULL) == 2 &&
                    wcscmp(names, L"sub|latest both|") == 0 &&
                    count_in_file(s->rclone_log, "|lsjson|-R|--max-depth|2|--no-mimetype|--include|/both/**|--|fk:clash\n") == 1,
                "A folder beside a file of its name: what is in it, read through the folder above");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\clash\\both\\latest both", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "real"),
                "...a file there named like a version of the other is copied itself");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Listings dropped");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\clash\\both\\latest both", s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "real"),
                "...also when not listed lately");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\clash\\[x]", names, _countof(names), NULL) == 1 &&
                    wcscmp(names, L"in.txt|") == 0,
                "...a name with characters of rclone's patterns");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\clash\\both", names, _countof(names), NULL) == 1 &&
                    wcscmp(names, L"latest both|") == 0,
                "...as of a time, without the folders that held nothing");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\clash", names, _countof(names), NULL) == 3, "The folder above");
    answer.button    = 1007;
    g_copydata.count = 0;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\clash\\both", &answer) == FS_EXEC_OK, "File versions");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk [versions]\\clash\\both\\") == 0,
                "...of such a file go to where the path means its versions");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [versions]\\clash", names, _countof(names), NULL) == 3 &&
                    wcscmp(names, L"both|gone|versions.csv|") == 0 &&
                    list_names(p, L"\\Plain\\fk [versions]\\clash\\both", names, _countof(names), NULL) == 2 &&
                    wcsstr(names, L"latest both|") &&
                    get_file(p, L"\\Plain\\fk [versions]\\clash\\both\\latest both", s->local, FS_COPYFLAGS_OVERWRITE,
                             NULL) == FS_FILE_OK && file_is(s->local, "abc"),
                "...and list them");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\clash", names, _countof(names), NULL) == 4 &&
                    wcscmp(names, L"both|gone|gone|deleted.csv|") == 0 &&
                    list_names(p, L"\\Plain\\fk [deleted]\\clash\\both", names, _countof(names), NULL) == 3 &&
                    wcscmp(names, L"sub|y.txt|deleted.csv|") == 0,
                "Deleted files: the folder beside a file, and what was deleted from it");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\clash\\gone", names, _countof(names), NULL) == 2 &&
                    wcscmp(names, L"y.txt|deleted.csv|") == 0,
                "...the same beside a deleted file");

    /* The files of a folder that have earlier versions: "File versions" on it, "<remote> [versions]" */
    reset_callbacks(1);
    answer.button    = 1007;
    g_copydata.count = 0;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\vers", &answer) == FS_EXEC_OK, "File versions of a folder");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk [versions]\\vers\\") == 0,
                "...goes to <remote> [versions]");
    WIN32_FIND_DATAW entry;
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [versions]\\vers", names, _countof(names), NULL) == 6 &&
                    wcscmp(names, L"gone.txt|olddir|other.txt|report-v2026-10-01-000000-000.docx|report.docx|versions.csv|") == 0 &&
                    find_entry(p, L"\\Plain\\fk [versions]\\vers", L"report.docx", &entry) &&
                    (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                "Listed: the files with earlier versions, as folders, also a deleted one, and the folders holding such files");
    runs = count_lines(s->rclone_log);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [versions]\\vers\\report.docx", names, _countof(names), NULL) == 4 &&
                    wcsstr(names, L"latest report.docx|") && count_lines(s->rclone_log) == runs + 2,
                "...in each its versions, listed at once");
    swprintf_s(path, _countof(path), L"\\Plain\\fk [versions]\\vers\\report.docx\\%ls report.docx", newer);
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK &&
                    file_is(s->local, "2026-12-01T12:00:00.250999999Z"),
                "...copied from there");
    swprintf_s(path, _countof(path), L"\\Plain\\fk [versions]\\vers\\report.docx\\%ls (deleted) report.docx", marker);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Listings dropped");
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_OK && g_e2e_msg_dialogs == 0 &&
                    GetFileAttributesExW(s->local, GetFileExInfoStandard, &empty) && empty.nFileSizeLow == 0,
                "...a deletion marker as an empty file, also when not listed lately");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk\\vers\\report.docx\\2020-01-01 00.00.00.000 +0000 (deleted) report.docx",
                         s->local, FS_COPYFLAGS_OVERWRITE, NULL) != FS_FILE_OK ||
                    !GetFileAttributesExW(s->local, GetFileExInfoStandard, &empty) || empty.nFileSizeLow != 0,
                "...but no file for a deletion that never was");
    answer.button = IDCANCEL;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk [versions]\\vers\\report.docx", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Type: file\r\n") && answer.versions_enabled && !answer.size_enabled &&
                    command_is(&answer, s->dir, L"lsl \"fk:vers/report.docx\""),
                "Alt+Enter on such a file: the file, not a folder");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk [versions]\\vers", &answer) == FS_EXEC_OK &&
                    !answer.versions_enabled && answer.deleted_enabled && answer.time_enabled,
                "...on a folder there");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Listings dropped");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [versions]\\vers\\gone.txt", names, _countof(names), NULL) == 3 &&
                    list_names(p, L"\\Plain\\fk [versions]\\folders", names, _countof(names), NULL) == 2 &&
                    wcscmp(names, L"gone|live|") == 0,
                "Not listed before: a deleted file's versions; a folder, without those having no earlier versions");

    /* The lists the plugin makes in those folders, semicolons as CsvSeparator says */
    EXPECT_TRUE(write_fake_ini(s, L"CsvSeparator=;"), "The separator set");
    char row[1024], conf_utf8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, s->dir, -1, conf_utf8, (int)sizeof(conf_utf8), NULL, NULL);
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk [versions]\\vers\\versions.csv", s->local, FS_COPYFLAGS_OVERWRITE, NULL) ==
                        FS_FILE_OK &&
                    count_in_file(s->local, "\xEF\xBB\xBFname;version;timestamp;bytes;path;version at;rclone command\r\n") == 1,
                "versions.csv");
    snprintf(row, sizeof(row), ";4;fk:vers/report.docx;2026-12-01T12:00:00.250999999Z;\"rclone --config \"\"%s\\plain.conf\"\" lsl "
             "\"\"fk:vers/report.docx\"\" --s3-version-at 2026-12-01T12:00:00.250999999Z\"\r\n", conf_utf8);
    EXPECT_TRUE(count_in_file(s->local, row) == 1 && count_in_file(s->local, "\nreport.docx;earlier;2026-") == 2,
                "...the earlier versions with their size, path, time for rclone and command");
    EXPECT_TRUE(count_in_file(s->local, "\nreport.docx;latest;2026-") == 1 &&
                    count_in_file(s->local, ";5;fk:vers/report.docx;;\"rclone ") == 1,
                "...the latest version without a time for rclone");
    EXPECT_TRUE(count_in_file(s->local, "\nreport.docx;deleted;2026-11-") == 1 &&
                    count_in_file(s->local, ";;fk:vers/report.docx;;\r\n") == 1 &&
                    count_in_file(s->local, "\ngone.txt;deleted;2026-11-15 ") == 1 &&
                    count_in_file(s->local, "olddir") == 0,
                "...the deletions, also of a deleted file; no folders");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\vers", names, _countof(names), NULL) == 4 &&
                    get_file(p, L"\\Plain\\fk [deleted]\\vers\\deleted.csv", s->local, FS_COPYFLAGS_OVERWRITE, NULL) ==
                        FS_FILE_OK &&
                    count_in_file(s->local, "name;deleted;last version;bytes;path;version at;rclone command\r\n") == 1 &&
                    count_in_file(s->local, "\ngone.txt;2026-11-15 ") == 1 &&
                    count_in_file(s->local, ";7;fk:vers/gone.txt;2026-11-01T08:00:00.000999999Z;\"rclone ") == 1 &&
                    count_in_file(s->local, "report.docx") == 0,
                "deleted.csv: the deleted files only");
    reset_callbacks(1);
    wcscpy_s(path, _countof(path), L"\\Plain\\fk [deleted]\\vers\\deleted.csv");
    EXPECT_TRUE(execute(p, path, L"properties") == FS_EXEC_OK &&
                    g_e2e_msg_dialogs == 1 && wcsstr(g_e2e_last_msg, L"Not on the remote") != NULL,
                "Alt+Enter on it: what it is");
    EXPECT_TRUE(write_fake_ini(s, L""), "The INI restored");
    reset_callbacks(1);

    /* The deleted files of a folder: "Deleted files", "<remote> [deleted]" */
    g_copydata.count = 0;
    answer.button    = 1011;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\vers", &answer) == FS_EXEC_OK &&
                    answer.deleted_enabled && answer.size_enabled,
                "Alt+Enter on a folder of an S3 remote: Deleted files offered");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk [deleted]\\vers\\") == 0,
                "...going to the folder's deleted files");
    answer.button = IDCANCEL;
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\vers", names, _countof(names), NULL) == 4 &&
                    wcscmp(names, L"gone.txt|olddir|report-v2026-10-01-000000-000.docx|deleted.csv|") == 0,
                "Listed: the files without a latest version, and the folders holding such files");
    WIN32_FIND_DATAW gone;
    FILETIME deleted_ft = {0, 0}, stored_ft = {0, 0};
    SYSTEMTIME deleted_utc = {2026, 11, 0, 15, 10, 0, 0, 500}, stored_utc = {2026, 11, 0, 1, 8, 0, 0, 0};
    SystemTimeToFileTime(&deleted_utc, &deleted_ft);
    SystemTimeToFileTime(&stored_utc, &stored_ft);
    EXPECT_TRUE(find_entry(p, L"\\Plain\\fk [deleted]\\vers", L"gone.txt", &gone) && gone.nFileSizeLow == 7 &&
                    CompareFileTime(&gone.ftLastWriteTime, &deleted_ft) == 0,
                "...a deleted file as its last version, dated when it was deleted");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk [deleted]\\vers\\gone.txt", s->local, FS_COPYFLAGS_OVERWRITE, &gone) ==
                        FS_FILE_OK &&
                    file_is(s->local, "2026-11-01T08:00:00.000999999Z"),
                "...copied as its last version");
    WIN32_FILE_ATTRIBUTE_DATA local_attr;
    EXPECT_TRUE(GetFileAttributesExW(s->local, GetFileExInfoStandard, &local_attr) &&
                    CompareFileTime(&local_attr.ftLastWriteTime, &stored_ft) == 0,
                "...dated when that version was stored");
    answer.button = 1007;
    g_copydata.count = 0;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk [deleted]\\vers\\gone.txt", &answer) ==
                        FS_EXEC_OK &&
                    answer.versions_enabled && !answer.deleted_enabled &&
                    wcsstr(answer.details, L"Deleted file fk:vers\\gone.txt\r\nDeleted: 2026-11-15 ") &&
                    wcsncmp(answer.initial, L"2026-11-01 ", 11) == 0,
                "Alt+Enter on it: when it was deleted, the time of its last version proposed");
    EXPECT_TRUE(command_is(&answer, s->dir,
                           L"lsl \"fk:vers/gone.txt\" --s3-version-at 2026-11-01T08:00:00.000999999Z"),
                "...and used in the command");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) &&
                    wcscmp(got, L"\\\\\\TCRcloneBrowser\\Plain\\fk\\vers\\gone.txt\\") == 0,
                "...File versions goes to its versions");
    answer.button = IDCANCEL;
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers\\gone.txt\\", names, _countof(names), NULL) == 3 &&
                    wcsstr(names, L"(deleted) gone.txt|") != NULL && wcsstr(names, L"latest") == NULL,
                "The versions of a file deleted since: listed though it is not there");
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Listings dropped");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk [deleted]\\vers\\gone.txt", s->local, FS_COPYFLAGS_OVERWRITE, NULL) ==
                        FS_FILE_OK &&
                    file_is(s->local, "2026-11-01T08:00:00.000999999Z"),
                "A deleted file not listed lately: its versions listed, the last one copied");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk [deleted]\\vers\\report.docx", s->local, FS_COPYFLAGS_OVERWRITE, NULL) !=
                    FS_FILE_OK,
                "...a file that is there is no deleted one");
    EXPECT_TRUE(count_in_file(s->rclone_log, "--s3-version-deleted|--s3-version-at") == 0 &&
                    count_in_file(s->rclone_log, "--s3-version-at|--s3-version-deleted") == 0,
                "Deletion markers never asked for as of a time");

    /* A remote of another type lists no versions; a version's name then is an ordinary path */
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Types dropped");
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk\\vers\\report.docx", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND,
                "Type local: a file's path is no folder");
    int as_of_runs = count_in_file(s->rclone_log, "2026-12-01T12:00:00.250999999Z");
    swprintf_s(path, _countof(path), L"\\Plain\\fk\\vers\\report.docx\\%ls report.docx", newer);
    EXPECT_TRUE(get_file(p, path, s->local, FS_COPYFLAGS_OVERWRITE, NULL) != FS_FILE_OK &&
                    count_in_file(s->rclone_log, "2026-12-01T12:00:00.250999999Z") == as_of_runs,
                "...and a version's name copies no version");
    EXPECT_TRUE(count_in_file(s->rclone_log, "VERSIONING SET") == 0 &&
                    count_in_file(s->rclone_log, "can't use --s3-versions") == 0,
                "Versioning never set, versions never asked for as of a time");
}

static void fake_as_of(FakeSetup* s) {
    const Plugin* p = &s->p;
    static WCHAR names[2048], expected[MAX_PATH * 2], got[MAX_PATH * 2], clip[MAX_PATH * 2];
    static DialogAnswer answer;
    DWORD error = 0;
    WCHAR root[] = L"\\";
    reset_callbacks(1);

    /* The time rclone gets: 2026-12-01 12:00:00 local, in UTC */
    SYSTEMTIME local = {2026, 12, 2, 1, 12, 0, 0, 0}, utc;
    char rclone_time[128], expected_run[256];
    WCHAR zone[16], zone_typed[16];
    EXPECT_TRUE(TzSpecificLocalTimeToSystemTime(NULL, &local, &utc), "Local time in UTC");
    snprintf(rclone_time, sizeof(rclone_time), "--s3-version-at|%04u-%02u-%02uT%02u:%02u:%02u.000999999Z|--b2-version-at|"
             "%04u-%02u-%02uT%02u:%02u:%02u.000999999Z|", utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute,
             utc.wSecond, utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);
    local_zone(&local, 0, zone, _countof(zone));
    local_zone(&local, ':', zone_typed, _countof(zone_typed));

    /* Not offered for a remote of type local without VersionAt */
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\dir", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 1 &&
                    wcsstr(g_e2e_last_msg, L"only of S3 and B2") && wcsstr(g_e2e_last_msg, L"'local'"),
                "A remote of another type is not listed as of a time, and the user is told why");
    EXPECT_TRUE(count_in_file(s->rclone_log, "version-at") == 0, "...rclone never got the time");
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-13-01 12.00.00]\\dir", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 0 &&
                    list_names(p, L"\\Plain\\f[2026-12-01 12.00.00]", names, _countof(names), &error) == -1 &&
                    list_names(p, L"\\Plain\\fk [2026-12-01 12:00:00]", names, _countof(names), &error) == -1,
                "A label that is no time names no folder");
    answer.caption = L"fk properties";
    answer.button  = IDCANCEL;
    answer.time    = NULL;
    answer.steps[0]      = 1009;
    answer.steps_wait[0] = L"counted in";
    answer.steps[1]      = 1010;
    answer.steps_wait[1] = L"Free:";
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir", &answer) == FS_EXEC_OK && answer.shown &&
                    !answer.found && g_e2e_msg_dialogs == 0 && wcsstr(answer.note, L"only of S3 and B2") &&
                    !answer.time_enabled && !answer.go_enabled && !answer.deleted_enabled && answer.size_enabled &&
                    answer.default_id == IDCANCEL,
                "Alt+Enter on a folder of a remote of type local: its properties, the note saying why it is not "
                "offered as of a time");
    EXPECT_TRUE(wcsstr(answer.details, L"Folder fk:dir\r\n") != NULL &&
                    wcsstr(answer.details, L"Size of fk:\\dir:\r\n  3 files, 12345 bytes (12.1 KiB)\r\n"
                                           L"  1 of them of unknown size, not counted") != NULL &&
                    wcsstr(answer.details, L"Space of fk:\r\n  Total: 1099511627776 bytes (1.00 TiB)\r\n"
                                           L"  Used: 1073741824 bytes (1.00 GiB)\r\n  Free: ") != NULL,
                "...Size and Space read on a worker and added to the details");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|size|--json|--|fk:dir\n") == 1 &&
                    count_in_file(s->rclone_log, "|about|--json|--|fk:\n") == 1,
                "...rclone size of the folder and rclone about of the remote");
    answer.steps[0]      = 1009;
    answer.steps_wait[0] = L"(rclone size)...";
    answer.steps[1]      = 1009;
    answer.steps_wait[1] = L"stopped after";
    ULONGLONG started    = GetTickCount64();
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\slowdir", &answer) == FS_EXEC_OK &&
                    wcsstr(answer.details, L"Size of fk:\\slowdir: stopped after") != NULL &&
                    GetTickCount64() - started < 10000,
                "...its button stops a long count");
    answer.steps[0]      = 1010;
    answer.steps_wait[0] = L"(rclone about)...";
    started              = GetTickCount64();
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Plain\\fk\\dir\\a.txt", &answer) == FS_EXEC_OK &&
                    !answer.size_enabled && wcsstr(answer.details, L"Name: a.txt\r\nType: file\r\nSize: 5 bytes\r\n") &&
                    wcsstr(answer.details, L"(No hashes: a remote of type local") && !wcsstr(answer.details, L"Hash md5") &&
                    GetTickCount64() - started < 10000,
                "On a file: its details, no hashes from a local disk; closed while Space runs");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|lsjson|--stat|--metadata|--|fk:dir/a.txt\n") == 1,
                "...read with lsjson --stat --metadata");
    fake_command_line(s);
    reset_callbacks(1);
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [deleted]\\vers", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 1 &&
                    wcsstr(g_e2e_last_msg, L"Deleted files are listed only on S3 and B2"),
                "No deleted files of a remote of type local, and the user is told why");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [versions]\\vers", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && wcsstr(g_e2e_last_msg, L"Earlier versions of files are listed only on"),
                "...nor files with earlier versions");

    /* Type s3: offered without VersionAt; Alt+Enter in a bucket reads its versioning */
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", L"s3");
    reset_callbacks(1);
    HWND total_cmd = fake_total_cmd();
    EXPECT_TRUE(total_cmd != NULL, "A stand-in for Total Commander's window");
    g_copydata.count = 0;
    answer.time      = L" 2026-12-01 12:00 ";
    answer.button    = 1003;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\ver-on", &answer) == FS_EXEC_OK && answer.found &&
                    g_e2e_msg_dialogs == 0,
                "Alt+Enter in a bucket of an S3 remote: the dialog");
    EXPECT_TRUE(wcsstr(answer.note, L"'ver-on' keeps earlier versions") != NULL, "...saying the bucket keeps versions");
    EXPECT_TRUE(answer.default_id == 1003 && answer.focus_id == 1004 && answer.go_enabled,
                "...Go to folder the default, the time focused");
    EXPECT_TRUE(wcslen(answer.initial) == 26 && answer.initial[10] == L' ' && answer.initial[13] == L':' &&
                    answer.initial[19] == L' ' && answer.initial[23] == L':',
                "...proposing now as YYYY-MM-DD HH:MM:SS +HH:MM");
    swprintf_s(expected, _countof(expected), L"\\\\\\TCRcloneBrowser\\Plain\\fk [2026-12-01 12.00.00%ls]\\ver-on\\",
               zone);
    EXPECT_WSTR_EQ(answer.path, expected, "...the folder as of the time typed, with the local zone");
    EXPECT_TRUE(g_copydata.count == 0, "...Total Commander asked only once Alt+Enter returned");
    pump_messages(300);
    EXPECT_TRUE(g_copydata.count == 1 && copydata_path(got, _countof(got)) && wcscmp(got, answer.path) == 0,
                "...then to go there (WM_COPYDATA CD)");
    EXPECT_TRUE(count_in_file(s->rclone_log, "|backend|versioning|--|fk:ver-on\n") == 1 &&
                    count_in_file(s->rclone_log, "VERSIONING SET") == 0 && count_in_file(s->rclone_log, "|backend|") == 1,
                "Versioning read once, exactly `backend versioning -- fk:<bucket>`");
    reset_callbacks(1);
    answer.time   = NULL;
    answer.button = IDCANCEL;
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\ver-on", &answer) == FS_EXEC_OK &&
                    answer.versions_enabled && answer.deleted_enabled,
                "A bucket with versioning: File versions and Deleted files");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\ver-off", &answer) == FS_EXEC_OK &&
                    !answer.versions_enabled && !answer.deleted_enabled && !answer.time_enabled &&
                    !answer.go_enabled && !answer.found && answer.default_id == IDCANCEL,
                "A bucket that never had versioning: neither, nor an earlier time");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\ver-off\\a.txt", &answer) == FS_EXEC_OK &&
                    !answer.versions_enabled && !answer.deleted_enabled &&
                    !answer.time_enabled && wcsstr(answer.note, L"keeps no earlier versions (versioning Unversioned)"),
                "...on a file in it too; the note says why");
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\ver-on\\a.txt", &answer) == FS_EXEC_OK && answer.found,
                "On a file in a bucket with versioning");
    EXPECT_TRUE(wcsstr(answer.path, L"\\Plain\\fk [") != NULL && wcsstr(answer.path, L"]\\ver-on\\") != NULL &&
                    wcsstr(answer.path, L"a.txt") == NULL,
                "...a file's folder");
    answer.time = L"2026-02-30";
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk\\denied", &answer) == FS_EXEC_OK && answer.found &&
                    answer.versions_enabled && wcsstr(answer.note, L"could not be read: ") && wcsstr(answer.note, L"AccessDenied") &&
                    wcsstr(answer.path, L"Not a date and time") && !answer.go_enabled,
                "Versioning that cannot be read is a note; a day that does not exist disables Go to folder");
    answer.time = L"";
    EXPECT_TRUE(properties_with_dialog(p, total_cmd, L"\\Plain\\fk [2026-12-01 12.00.00]\\ver-on", &answer) ==
                        FS_EXEC_OK &&
                    wcsncmp(answer.initial, L"2026-12-01 12:00:00", 19) == 0 && wcscmp(answer.initial + 19, zone_typed) == 0 &&
                    wcscmp(answer.path, L"\\\\\\TCRcloneBrowser\\Plain\\fk\\ver-on\\") == 0,
                "From a folder as of a time: that time proposed; emptied, the remote as it is now");
    EXPECT_TRUE(wcsstr(answer.command, L"lsl \"fk:ver-on\" --s3-version-at 2026-") != NULL &&
                    wcsstr(answer.command, L"Z --max-depth 1") != NULL &&
                    !wcsstr(answer.command, L"--s3-versions"),
                "...the command with that time instead of the versions");
    EXPECT_TRUE(list_names(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\dir", names, _countof(names), NULL) == 5,
                "A folder of an S3 remote as of a time");
    snprintf(expected_run, sizeof(expected_run), "|%slsjson|--no-mimetype|--|fk:dir\n", rclone_time);
    EXPECT_TRUE(count_in_file(s->rclone_log, expected_run) == 1, "...listed with --s3-version-at and --b2-version-at");
    EXPECT_TRUE(get_file(p, L"\\Plain\\fk [2026-12-01 12.00.00]\\dir\\a.txt", s->local, FS_COPYFLAGS_OVERWRITE, NULL) ==
                    FS_FILE_OK,
                "...a file copied from it");
    snprintf(expected_run, sizeof(expected_run), "|%scat|--|fk:dir/a.txt\n", rclone_time);
    EXPECT_TRUE(count_in_file(s->rclone_log, expected_run) == 1, "...with the time too");
    SetEnvironmentVariableW(L"FAKE_RCLONE_F_TYPE", NULL);
    EXPECT_TRUE(s->p.disconnect_w(root) || TRUE, "Remembered types dropped");

    /* VersionAt names a remote of another type (crypt over S3...): offered, the type in the note */
    reset_callbacks(1);
    answer.time   = L"2026-12-01T12.00.00";
    answer.button = 1002;
    clipboard_text(L"before", clip, _countof(clip));
    EXPECT_TRUE(properties_with_dialog(p, NULL, L"\\Enc\\fk\\dir", &answer) == FS_EXEC_OK && answer.found &&
                    wcsstr(answer.note, L"type 'local'") && answer.default_id == 1002 && !answer.go_enabled,
                "[Config: Enc] VersionAt=fk: the dialog; without Total Commander's window Copy path");
    clipboard_text(NULL, clip, _countof(clip));
    swprintf_s(expected, _countof(expected), L"\\\\\\TCRcloneBrowser\\Enc\\fk [2026-12-01 12.00.00%ls]\\dir\\", zone);
    EXPECT_TRUE(wcscmp(answer.path, expected) == 0 && wcscmp(clip, expected) == 0, "...puts the folder there");
    EXPECT_TRUE(list_names(p, L"\\Enc\\fk [2026-12-01 12.00.00]\\dir", names, _countof(names), NULL) == 5,
                "...and it lists");
    EXPECT_TRUE(list_names(p, L"\\PwCmd\\fk [2026-12-01 12.00.00]\\dir", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND,
                "Another alias of the same file without VersionAt: not offered for type local");
    EXPECT_TRUE(count_in_file(s->rclone_log, "VERSIONING SET") == 0, "Versioning was never set");

    /* The same instant written with its zone, with milliseconds */
    swprintf_s(expected, _countof(expected), L"\\Enc\\fk [2026-12-01 12.00.00.000%ls]\\dir", zone);
    snprintf(expected_run, sizeof(expected_run), "|%slsjson|--no-modtime|--no-mimetype|--|fk:dir\n", rclone_time);
    int before = count_in_file(s->rclone_log, expected_run);
    EXPECT_TRUE(list_names(p, expected, names, _countof(names), NULL) == 5, "A label with milliseconds and the zone");
    EXPECT_TRUE(count_in_file(s->rclone_log, expected_run) == before + 1, "...is the same time for rclone");
    fake_versions(s, total_cmd);
}

static void test_fake_rclone(void) {
    static FakeSetup s;
    EXPECT_TRUE(fake_setup(&s, L"rclone_dll_fake"), "Set up the plugin with the fake rclone");
    fake_browse_and_copy(&s);
    fake_encrypted(&s);
    fake_as_of(&s); /* These last: their Disconnects add to the connection log the others count */
    fake_alias(&s);
    fake_crypt(&s);
    fake_teardown(&s);
}

/* rclone.exe missing, too old, or something else: refused before anything else is run */
static void test_unusable_rclone(void) {
    WCHAR dir[MAX_PATH], ini[MAX_PATH], exe[MAX_PATH], names[256];
    DWORD error = 0;
    EXPECT_TRUE(make_unique_dir(L"rclone_dll_old", dir, MAX_PATH), "Create plugin directory");
    swprintf_s(ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", dir);
    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy");
    init_with_callbacks(&p);

    reset_callbacks(1);
    EXPECT_TRUE(write_file(ini, "[Settings]\r\nRclonePath=not-there.exe\r\n"), "RclonePath that is not there");
    EXPECT_TRUE(list_names(&p, L"\\DefaultConfig", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED &&
                    g_e2e_msg_dialogs == 1 && wcsstr(g_e2e_last_msg, L"[DefaultConfig] RclonePath=not-there.exe") &&
                    wcsstr(g_e2e_last_msg, L"neither in the plugin folder nor in PATH"),
                "A missing rclone.exe is reported");

    /* Copies of the fake under other names: the plugin remembers a version per file */
    static const struct { const WCHAR* name; const WCHAR* var; const WCHAR* value; const WCHAR* message; } cases[] = {
        {L"old.exe", L"FAKE_RCLONE_VERSION", L"1.75.0", L"is rclone 1.75.0. The plugin needs rclone 1.75.1 or newer"},
        {L"other.exe", L"FAKE_RCLONE_VERSION_TEXT", L"1", L"does not report its version as rclone does"},
    };
    for (size_t i = 0; i < _countof(cases); ++i) {
        swprintf_s(exe, MAX_PATH, L"%ls\\%ls", dir, cases[i].name);
        EXPECT_TRUE(CopyFileW(g_fake_rclone, exe, FALSE), "Copy the fake rclone");
        EXPECT_TRUE(write_utf8(ini, L"[Settings]\r\nRclonePath=%ls\r\n", cases[i].name), "Write INI");
        SetEnvironmentVariableW(cases[i].var, cases[i].value);
        reset_callbacks(1);
        BOOL refused = list_names(&p, L"\\DefaultConfig", names, _countof(names), &error) == -1 && error == ERROR_ACCESS_DENIED;
        SetEnvironmentVariableW(cases[i].var, NULL);
        EXPECT_TRUE(refused && g_e2e_msg_dialogs == 1 && wcsstr(g_e2e_last_msg, cases[i].message) &&
                        g_e2e_pwd_prompts == 0,
                    "An unusable rclone is refused with the reason, before any prompt");
    }
    swprintf_s(exe, MAX_PATH, L"%ls\\old.exe", dir);
    WCHAR local[MAX_PATH];
    swprintf_s(local, MAX_PATH, L"%ls\\x.txt", dir);
    EXPECT_TRUE(write_file(ini, "[Settings]\r\nRclonePath=old.exe\r\n"), "Write INI");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", L"1.75.0");
    reset_callbacks(1);
    int copied = get_file(&p, L"\\DefaultConfig\\fk\\ok", local, 0, NULL);
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION", NULL);
    EXPECT_TRUE(copied == FS_FILE_READERROR && GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES &&
                    wcsstr(g_e2e_last_msg, L"1.75.1"),
                "An old rclone copies nothing either");

    /* An rclone that hangs on `rclone version`: ESC ends the check, nothing else is started */
    swprintf_s(exe, MAX_PATH, L"%ls\\hang.exe", dir);
    EXPECT_TRUE(CopyFileW(g_fake_rclone, exe, FALSE), "Copy the fake rclone");
    EXPECT_TRUE(write_file(ini, "[Settings]\r\nRclonePath=hang.exe\r\n"), "Write INI");
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION_HANG", L"1");
    reset_callbacks(1);
    g_e2e_force_abort  = TRUE;
    ULONGLONG started  = GetTickCount64();
    BOOL cancelled     = list_names(&p, L"\\DefaultConfig", names, _countof(names), &error) == -1 && error == ERROR_CANCELLED;
    copied             = get_file(&p, L"\\DefaultConfig\\fk\\ok", local, 0, NULL);
    ULONGLONG took     = GetTickCount64() - started;
    g_e2e_force_abort  = FALSE;
    SetEnvironmentVariableW(L"FAKE_RCLONE_VERSION_HANG", NULL);
    EXPECT_TRUE(cancelled && copied == FS_FILE_USERABORT && took < 10000 && g_e2e_msg_dialogs == 0 &&
                    GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES,
                "ESC ends the version check of a listing and of a copy, without a message");

    unload_plugin_copy(&p, dir);
    delete_tree(dir);
}

/* ------------------------------------------------------------------------------------------ */
/* The plugin with the real rclone                                                            */
/* ------------------------------------------------------------------------------------------ */

#define LIVE_PASSWORD L"live-pass 42"

/* Runs `cmd` hidden and returns its exit code, or -1 */
static int run_process(WCHAR* cmd) {
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    DWORD code = (DWORD)-1;
    if (WaitForSingleObject(pi.hProcess, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

/*
 * tmp\rclone.exe with a local remote: a plain configuration file and an encrypted one, used with a
 * typed password, a password command written in the INI and one taken from an environment
 * variable, all in folders with spaces and non-ASCII
 */
static void test_live_rclone(void) {
    WCHAR exe[MAX_PATH], cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    swprintf_s(exe, MAX_PATH, L"%ls\\tmp\\rclone.exe", cwd);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        printf("[SKIP] test_live_rclone: no tmp\\rclone.exe\n");
        return;
    }
    WCHAR dir[MAX_PATH], data[MAX_PATH], sub[MAX_PATH], file[MAX_PATH], plain[MAX_PATH], enc[MAX_PATH];
    WCHAR pw_cmd[MAX_PATH], ini[MAX_PATH], local[MAX_PATH], log[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"rclone_dll_live é", dir, MAX_PATH), "Create plugin directory");
    swprintf_s(data, MAX_PATH, L"%ls\\data", dir);
    swprintf_s(sub, MAX_PATH, L"%ls\\sub dir", data);
    swprintf_s(file, MAX_PATH, L"%ls\\日本 b.txt", sub);
    swprintf_s(plain, MAX_PATH, L"%ls\\plain.conf", dir);
    swprintf_s(enc, MAX_PATH, L"%ls\\enc.conf", dir);
    swprintf_s(pw_cmd, MAX_PATH, L"%ls\\get pw.cmd", dir);
    swprintf_s(ini, MAX_PATH, L"%ls\\TCRcloneBrowser.ini", dir);
    swprintf_s(local, MAX_PATH, L"%ls\\copy.txt", dir);
    swprintf_s(log, MAX_PATH, L"%ls\\plugin.log", dir);
    CreateDirectoryW(data, NULL);
    CreateDirectoryW(sub, NULL);
    EXPECT_TRUE(write_file(file, "live data"), "Fixture file");
    EXPECT_TRUE(write_utf8(plain, L"[loc]\ntype = local\n\n[data]\ntype = alias\nremote = loc:%ls\n", data) &&
                    CopyFileW(plain, enc, FALSE),
                "Configuration files");
    EXPECT_TRUE(write_utf8(pw_cmd, L"@echo %ls\r\n", LIVE_PASSWORD), "Password command");

    /* `rclone config encryption set` takes the new password from the password command */
    WCHAR command[MAX_PATH * 3], quoted_cmd[MAX_PATH + 2];
    swprintf_s(quoted_cmd, _countof(quoted_cmd), L"\"%ls\"", pw_cmd);
    swprintf_s(command, _countof(command), L"\"%ls\" --config \"%ls\" config encryption set", exe, enc);
    SetEnvironmentVariableW(L"RCLONE_PASSWORD_COMMAND", quoted_cmd);
    int rc = run_process(command);
    SetEnvironmentVariableW(L"RCLONE_PASSWORD_COMMAND", NULL);
    if (rc != 0 || count_in_file(enc, "RCLONE_ENCRYPT_V0:") != 1) {
        printf("[SKIP] test_live_rclone: this rclone cannot encrypt its configuration unattended\n");
        delete_tree(dir);
        return;
    }
    EXPECT_TRUE(write_utf8(ini,
                           L"[Settings]\r\nRclonePath=%ls\r\n[Logging]\r\nLogPath=%ls\r\n"
                           L"[Configs]\r\nPlain=plain.conf\r\nTyped=enc.conf\r\nInherited=enc.conf\r\nCommand=enc.conf\r\n"
                           L"[Config: Inherited]\r\nPasswordCommand=%%TCRB_LIVE_PW_COMMAND%%\r\n"
                           L"[Config: Command]\r\nPasswordCommand=get pw.cmd\r\n",
                           exe, log),
                "Write INI");

    /* As a user's own RCLONE_PASSWORD_COMMAND, which the plugin takes over only when the INI says so */
    SetEnvironmentVariableW(L"TCRB_LIVE_PW_COMMAND", quoted_cmd);

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy");
    init_with_callbacks(&p);
    WCHAR names[2048];
    DWORD error = 0;
    reset_callbacks(1);
    EXPECT_TRUE(list_names(&p, L"\\Plain", names, _countof(names), NULL) == 3 && wcscmp(names, L"loc|data|remotes.csv|") == 0,
                "The remotes of the live configuration");
    EXPECT_TRUE(list_names(&p, L"\\Plain\\data", names, _countof(names), NULL) == 1 && wcscmp(names, L"sub dir|") == 0,
                "A remote's root");
    WIN32_FIND_DATAW item;
    EXPECT_TRUE(find_entry(&p, L"\\Plain\\data\\sub dir", L"日本 b.txt", &item) && item.nFileSizeLow == 9,
                "A non-ASCII file in a folder with a space");
    EXPECT_TRUE(get_file(&p, L"\\Plain\\data\\sub dir\\日本 b.txt", local, 0, &item) == FS_FILE_OK &&
                    file_is(local, "live data"),
                "Copied");
    EXPECT_TRUE(get_file(&p, L"\\Plain\\data\\sub dir", local, FS_COPYFLAGS_OVERWRITE, NULL) == FS_FILE_NOTFOUND &&
                    file_is(local, "live data"),
                "A folder is not copied as a file");
    EXPECT_TRUE(list_names(&p, L"\\Plain\\data\\sub dir\\日本 b.txt", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND,
                "A file is no folder");
    EXPECT_TRUE(list_names(&p, L"\\Plain\\data\\nothing", names, _countof(names), &error) == -1 &&
                    error == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 0,
                "A missing folder");
    EXPECT_TRUE(list_names(&p, L"\\Plain\\nosuch", names, _countof(names), &error) == -1 && error == ERROR_PATH_NOT_FOUND,
                "A remote not in the file");

    g_e2e_password = LIVE_PASSWORD;
    reset_callbacks(0);
    EXPECT_TRUE(list_names(&p, L"\\Typed\\data\\sub dir", names, _countof(names), NULL) == 1 && g_e2e_pwd_prompts == 2,
                "Encrypted: asked, the wrong answer refused, the right one accepted");
    DeleteFileW(local);
    reset_callbacks(2);
    EXPECT_TRUE(get_file(&p, L"\\Typed\\data\\sub dir\\日本 b.txt", local, 0, NULL) == FS_FILE_OK &&
                    file_is(local, "live data") && g_e2e_pwd_prompts == 0,
                "Copied with the remembered password");
    EXPECT_TRUE(list_names(&p, L"\\Inherited\\data", names, _countof(names), NULL) == 1 && g_e2e_pwd_prompts == 0,
                "Encrypted with PasswordCommand=%VARIABLE% (a command line from the environment)");
    EXPECT_TRUE(list_names(&p, L"\\Command\\data", names, _countof(names), NULL) == 1 && g_e2e_pwd_prompts == 0,
                "Encrypted with a PasswordCommand in a folder with a space");
    g_e2e_password = FIXTURE_PASSWORD;
    EXPECT_TRUE(count_in_file_w(log, LIVE_PASSWORD) == 0, "The log holds no password");

    unload_plugin_copy(&p, dir);
    SetEnvironmentVariableW(L"TCRB_LIVE_PW_COMMAND", NULL);
    delete_tree(dir);
}

/* Fills `out` with `name` in the directory of this executable */
static BOOL path_next_to_exe(const WCHAR* name, WCHAR* out, size_t cap) {
    WCHAR exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;
    WCHAR* slash = wcsrchr(exe, L'\\');
    if (!slash) return FALSE;
    *slash = L'\0';
    return swprintf_s(out, cap, L"%ls\\%ls", exe, name) > 0;
}

/*
 * A test that hangs (a deadlock in the plugin, an rclone that never ends) must not keep a CI run
 * waiting for hours without a word: when no check has finished for WATCHDOG_MINUTES, say which one
 * finished last and what the connection log holds, and end the process. TerminateProcess, not
 * exit(): a deadlock may hold the loader lock, which exit() would need for DLL_PROCESS_DETACH.
 */
#ifndef WATCHDOG_MINUTES
#define WATCHDOG_MINUTES 10u
#endif
static DWORD WINAPI watchdog_thread(void* arg) {
    (void)arg;
    LONG seen       = -1;
    ULONGLONG since = GetTickCount64();
    for (;;) {
        Sleep(5000);
        LONG done = InterlockedCompareExchange(&g_checks_done, 0, 0);
        if (done != seen) {
            seen  = done;
            since = GetTickCount64();
            continue;
        }
        if (GetTickCount64() - since < WATCHDOG_MINUTES * 60000ull) continue;
        printf("[FAIL] Watchdog: no check finished for %u minutes; the last one was %s:%ld: %s\n", WATCHDOG_MINUTES,
               g_last_check_function, (long)g_last_check_line, g_last_check);
        if (TryAcquireSRWLockShared(&g_e2e_conn_log_lock)) {
            /* As UTF-8: printf("%ls") would stop at the first character the C locale cannot show */
            static char tail[3000 * 3 + 1];
            size_t len = wcslen(g_e2e_conn_log);
            int n = WideCharToMultiByte(CP_UTF8, 0, g_e2e_conn_log + (len > 3000 ? len - 3000 : 0), -1, tail,
                                        (int)sizeof(tail), NULL, NULL);
            ReleaseSRWLockShared(&g_e2e_conn_log_lock);
            printf("       End of the connection log:\n");
            if (n > 1) fwrite(tail, 1, (size_t)n - 1, stdout);
            printf("\n");
        }
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 3);
    }
}

int main(void) {
    /* No modal system dialog (crash, missing disk, failed start) may stop an unattended CI run */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
    /* Nor may a Debug CRT report: it goes to stderr (the plugin's own CRT does the same, see DllMain) */
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    HANDLE watchdog = CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    if (watchdog) CloseHandle(watchdog);
    printf("Running TCRcloneBrowser plugin DLL tests...\n");
    if (!path_next_to_exe(L"" RCLONE_WFX_FILE_NAME, g_plugin_dll, MAX_PATH) ||
        !path_next_to_exe(L"fake_rclone.exe", g_fake_rclone, MAX_PATH) ||
        !path_next_to_exe(L"pluginst.inf", g_pluginst_inf, MAX_PATH)) {
        printf("[FAIL] Cannot determine the directory of this executable.\n");
        return 1;
    }
    if (GetFileAttributesW(g_plugin_dll) == INVALID_FILE_ATTRIBUTES) {
        printf("[SKIP] %ls not found: DLL tests skipped.\n", g_plugin_dll);
        return 0;
    }

    /* Never pick up the developer's own %APPDATA%\GHISLER\TCRcloneBrowser.ini or rclone.conf */
    WCHAR appdata_dir[MAX_PATH];
    if (!make_unique_dir(L"rclone_dll_appdata", appdata_dir, MAX_PATH) ||
        swprintf_s(g_user_dir, MAX_PATH, L"%ls\\GHISLER", appdata_dir) <= 0 ||
        !(CreateDirectoryW(g_user_dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) ||
        !SetEnvironmentVariableW(L"APPDATA", appdata_dir)) {
        printf("[FAIL] Cannot set up a temporary %%APPDATA%%.\n");
        return 1;
    }

    test_export_surface();
    test_primary_ini_next_to_dll();
    test_user_ini_overrides_plugin_ini();
    test_fake_rclone();
    test_unusable_rclone();
    test_live_rclone();

    RemoveDirectoryW(g_user_dir);
    RemoveDirectoryW(appdata_dir);

    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    }
    printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
    return 1;
}
