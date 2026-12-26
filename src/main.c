#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifdef _MSC_VER
/* Windows SDK 10.0.26100 annotates the fourth parameter of SetThreadpoolTimer, a plain DWORD, as
   _In_opt_, which /analyze reports as C6553 at every call. This file has no SAL annotations of its
   own, so the check has nothing else to find here. */
#pragma warning(disable : 6553)
#endif
#include <windows.h>
#include <dpapi.h>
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
#include "fsplugin.h"
#include "config.h"
#include "csv.h"
#include "rclone_cli.h"
#include "log.h"
#include "version.h"
#include "resource.h"
#include "timestamp.h"

/* Longest configuration password, in characters with its NUL (a whole number of CryptProtectMemory blocks) */
#define SESSION_MAX_PASSWORD  512
#define SESSION_SLOTS         8
#define MAX_PASSWORD_ATTEMPTS 3
/*
 * Virtual file in the plugin root, listed only while passwords are cached and named after their
 * number ("<wastebasket> Forget 2 Passwords"): Enter on it (FsExecuteFileW "open") wipes them all
 * and has Total Commander re-read the root.
 * Any root name starting with FORGET_ENTRY_PREFIX is the command (the count may have changed since
 * the listing). The wastebasket emoji (U+1F5D1) keeps it apart from the configuration folders.
 */
#define FORGET_ENTRY_PREFIX L"\U0001F5D1 Forget "
#define WFX_RCLONE_TIMEOUT_MS (30u * 60u * 1000u) /* Safety net if a hung command is never aborted */
#define VERSION_TIMEOUT_MS    (60u * 1000u)       /* `rclone version` reads no configuration */

/* Host callbacks supplied by Total Commander in FsInitW */
static int            g_PluginNr     = 0;
static HMODULE        g_Module       = NULL; /* This DLL: its dialog */
static tProgressProcW g_ProgressProc = NULL;
static tLogProcW      g_LogProc      = NULL;
static tRequestProcW  g_RequestProc  = NULL;

/* Total Commander's connection log (see connection_announce) */
static volatile LONG g_ConnectionLogOn = FALSE; /* [Settings] ConnectionLog, applied by load_config */
static volatile LONG g_Connected       = FALSE; /* The connection was announced and not disconnected */
static void conn_log(BOOL deferred, const WCHAR* alias, const WCHAR* format, ...);
static void listing_cache_forget(const WCHAR* alias);
static void listing_cache_clear(void);

/*
 * In-memory password sessions: the password typed in for an encrypted rclone configuration, one
 * slot per configuration alias. Guarded by an SRW lock because Total Commander may call into the
 * plugin from background threads. Slots are wiped on a refused password, FsInitW, FsDisconnectW,
 * DLL unload, PasswordTimeoutSeconds expiry and the forget entry; the least recently cached one
 * makes room when all slots are taken. SRWLOCK_INIT keeps the lock usable even if DllMain never ran
 * (unit tests).
 *
 * The table lives in its own pages, allocated on first use:
 *  - VirtualLock keeps them out of the page file;
 *  - WerRegisterExcludedMemoryBlock (Windows 10+, looked up at run time) leaves them out of
 *    Windows Error Reporting crash dumps;
 *  - every cached password is encrypted with CryptProtectMemory(CRYPTPROTECTMEMORY_SAME_PROCESS),
 *    whose key never appears in the process, so a memory dump, the hibernation file or a page that
 *    escaped the lock holds ciphertext only. A password is decrypted into a stack buffer just for
 *    the rclone call and wiped right after it.
 * If encryption fails, the password is not cached at all (the user is asked again next time).
 *
 * A configuration with a PasswordCommand is never prompted for: rclone runs the command itself.
 */
typedef struct {
    BOOL  used;
    WCHAR alias[MAX_PATH];
    WCHAR password[SESSION_MAX_PASSWORD]; /* CryptProtectMemory ciphertext, never plaintext */
    ULONGLONG cached_at;                  /* GetTickCount64() when rclone first accepted it (last used) */
    ULONGLONG generation;                 /* Unique per session_put: tells a replaced password apart */
} SessionSlot;

_Static_assert(sizeof(((SessionSlot*)0)->password) % CRYPTPROTECTMEMORY_BLOCK_SIZE == 0,
               "CryptProtectMemory works on whole blocks");

typedef HRESULT (WINAPI *PFN_WerRegisterExcludedMemoryBlock)(const void*, DWORD);
typedef HRESULT (WINAPI *PFN_WerUnregisterExcludedMemoryBlock)(const void*);

static SessionSlot* g_Sessions           = NULL; /* SESSION_SLOTS slots in locked pages, or NULL */
static SIZE_T       g_SessionBytes       = 0;
static BOOL         g_SessionLocked      = FALSE; /* VirtualLock succeeded */
static BOOL         g_SessionWerExcluded = FALSE;
static ULONGLONG    g_SessionGeneration  = 0;
static volatile LONG g_ForgetCount       = 0; /* Bumped when every password is forgotten */
static SRWLOCK      g_SessionLock        = SRWLOCK_INIT;

/*
 * [Settings] PasswordTimeoutSeconds: a cached password is wiped this long after rclone first
 * accepted it (0 = keep until Total Commander exits); with PasswordTimeoutResetOnUse=yes, every
 * operation rclone completes with the cached password starts the interval again instead. A
 * thread-pool timer fires at the next expiry, so a password does not outlive its timeout while
 * Total Commander sits idle for days. GetTickCount64 keeps counting during sleep and hibernation.
 */
static ULONGLONG    g_PasswordTimeoutMs   = CONFIG_DEFAULT_PASSWORD_TIMEOUT_S * 1000ull;
static BOOL         g_PasswordResetOnUse  = FALSE; /* [Settings] PasswordTimeoutResetOnUse */
static PTP_TIMER    g_SessionTimer        = NULL;
static BOOL         g_SessionShuttingDown = FALSE; /* DLL unload: never create the timer again */

/* Allocates, locks and excludes the slot table from crash dumps; caller holds g_SessionLock */
static BOOL session_table_locked(void) {
    if (g_Sessions) return TRUE;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    SIZE_T page  = si.dwPageSize ? si.dwPageSize : 4096;
    SIZE_T bytes = (sizeof(SessionSlot) * SESSION_SLOTS + page - 1) / page * page;
    SessionSlot* table = (SessionSlot*)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!table) {
        log_write(L"Password cache unavailable: VirtualAlloc failed (Windows error %lu)", GetLastError());
        return FALSE;
    }
    g_SessionLocked = VirtualLock(table, bytes);
    if (!g_SessionLocked) {
        log_write(L"Password cache not locked in memory (Windows error %lu); passwords stay encrypted",
                  GetLastError());
    }
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    PFN_WerRegisterExcludedMemoryBlock reg =
        kernel ? (PFN_WerRegisterExcludedMemoryBlock)(void*)GetProcAddress(kernel, "WerRegisterExcludedMemoryBlock")
               : NULL;
    g_SessionWerExcluded = reg && SUCCEEDED(reg(table, (DWORD)bytes));
    g_Sessions     = table;
    g_SessionBytes = bytes;
    return TRUE;
}

/* Releases the slot table (DLL unload); caller holds g_SessionLock */
static void session_table_release_locked(void) {
    if (!g_Sessions) return;
    SecureZeroMemory(g_Sessions, g_SessionBytes);
    if (g_SessionWerExcluded) {
        HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        PFN_WerUnregisterExcludedMemoryBlock unreg =
            kernel ? (PFN_WerUnregisterExcludedMemoryBlock)(void*)GetProcAddress(kernel, "WerUnregisterExcludedMemoryBlock")
                   : NULL;
        if (unreg) unreg(g_Sessions);
    }
    if (g_SessionLocked) VirtualUnlock(g_Sessions, g_SessionBytes);
    VirtualFree(g_Sessions, 0, MEM_RELEASE);
    g_Sessions           = NULL;
    g_SessionBytes       = 0;
    g_SessionLocked      = FALSE;
    g_SessionWerExcluded = FALSE;
}

/*
 * Wipes one slot and drops the listings read with its password: what was read with a password is
 * not kept once the password is gone. Caller holds g_SessionLock.
 */
static void session_wipe_slot_locked(SessionSlot* slot) {
    if (slot->used) listing_cache_forget(slot->alias);
    SecureZeroMemory(slot, sizeof(*slot));
}

static void session_expire_locked(void);

static VOID CALLBACK session_timer_callback(PTP_CALLBACK_INSTANCE instance, PVOID context, PTP_TIMER timer) {
    (void)instance;
    (void)context;
    (void)timer;
    AcquireSRWLockExclusive(&g_SessionLock);
    session_expire_locked();
    ReleaseSRWLockExclusive(&g_SessionLock);
}

/* Arms the expiry timer to fire in due_ms (0: stop it); caller holds g_SessionLock */
static void session_arm_timer_locked(ULONGLONG due_ms) {
    if (due_ms == 0) {
        if (g_SessionTimer) SetThreadpoolTimer(g_SessionTimer, NULL, 0, 0);
        return;
    }
    if (!g_SessionTimer) {
        if (g_SessionShuttingDown) return;
        g_SessionTimer = CreateThreadpoolTimer(session_timer_callback, NULL, NULL);
        if (!g_SessionTimer) {
            log_write(L"Password timeout timer unavailable (Windows error %lu); expiry is checked on use only",
                      GetLastError());
            return;
        }
    }
    ULARGE_INTEGER due;
    due.QuadPart = (ULONGLONG)(-(LONGLONG)((due_ms + 100) * 10000)); /* Relative, 100 ns units */
    FILETIME ft;
    ft.dwLowDateTime  = due.LowPart;
    ft.dwHighDateTime = due.HighPart;
    SetThreadpoolTimer(g_SessionTimer, &ft, 0, 1000);
}

/* Wipes the passwords whose timeout elapsed and re-arms the timer; caller holds g_SessionLock */
static void session_expire_locked(void) {
    if (!g_Sessions) return;
    ULONGLONG now = GetTickCount64(), next_due = 0;
    for (int i = 0; i < SESSION_SLOTS; ++i) {
        SessionSlot* slot = &g_Sessions[i];
        if (!slot->used || g_PasswordTimeoutMs == 0) continue;
        ULONGLONG age = now - slot->cached_at;
        if (age >= g_PasswordTimeoutMs) {
            log_write(L"Cached password for '%ls' forgotten: PasswordTimeoutSeconds (%llu s) elapsed", slot->alias,
                      g_PasswordTimeoutMs / 1000);
            conn_log(TRUE, slot->alias, L"Password forgotten after PasswordTimeoutSeconds (%llu s)",
                     g_PasswordTimeoutMs / 1000);
            session_wipe_slot_locked(slot);
            continue;
        }
        ULONGLONG left = g_PasswordTimeoutMs - age;
        if (next_due == 0 || left < next_due) next_due = left;
    }
    session_arm_timer_locked(next_due);
}

/*
 * Applies [Settings] PasswordTimeoutSeconds and PasswordTimeoutResetOnUse; a shorter timeout also
 * applies to passwords already cached.
 */
static void apply_password_timeout(DWORD seconds, BOOL reset_on_use) {
    AcquireSRWLockExclusive(&g_SessionLock);
    g_PasswordResetOnUse = reset_on_use;
    ULONGLONG ms = (ULONGLONG)seconds * 1000ull;
    if (ms != g_PasswordTimeoutMs) {
        g_PasswordTimeoutMs = ms;
        session_expire_locked();
    }
    ReleaseSRWLockExclusive(&g_SessionLock);
}

static SessionSlot* session_find_locked(const WCHAR* alias) {
    if (!g_Sessions) return NULL;
    for (int i = 0; i < SESSION_SLOTS; ++i) {
        if (g_Sessions[i].used && _wcsicmp(g_Sessions[i].alias, alias) == 0) {
            return &g_Sessions[i];
        }
    }
    return NULL;
}

/*
 * Decrypts the password cached for `alias` into `out` (SESSION_MAX_PASSWORD characters; the caller
 * wipes it) and returns its generation for session_touch/session_forget. FALSE if none is cached.
 */
static BOOL session_get(const WCHAR* alias, WCHAR* out, ULONGLONG* out_generation) {
    BOOL found      = FALSE;
    *out_generation = 0;
    SecureZeroMemory(out, SESSION_MAX_PASSWORD * sizeof(WCHAR));
    AcquireSRWLockExclusive(&g_SessionLock);
    session_expire_locked();
    SessionSlot* slot = session_find_locked(alias);
    if (slot) {
        memcpy(out, slot->password, sizeof(slot->password));
        found = CryptUnprotectMemory(out, (DWORD)sizeof(slot->password), CRYPTPROTECTMEMORY_SAME_PROCESS);
        if (!found) {
            SecureZeroMemory(out, SESSION_MAX_PASSWORD * sizeof(WCHAR));
            session_wipe_slot_locked(slot);
        } else {
            out[SESSION_MAX_PASSWORD - 1] = L'\0';
            *out_generation               = slot->generation;
        }
    }
    ReleaseSRWLockExclusive(&g_SessionLock);
    return found;
}

/*
 * Stores (or replaces) the password rclone accepted for `alias`; the least recently cached slot
 * makes room if needed. FALSE when it could not be kept.
 */
static BOOL session_put(const WCHAR* alias, const WCHAR* password) {
    AcquireSRWLockExclusive(&g_SessionLock);
    if (!session_table_locked()) {
        ReleaseSRWLockExclusive(&g_SessionLock);
        return FALSE;
    }
    SessionSlot* slot = session_find_locked(alias);
    for (int i = 0; !slot && i < SESSION_SLOTS; ++i) {
        if (!g_Sessions[i].used) slot = &g_Sessions[i];
    }
    if (!slot) {
        slot = &g_Sessions[0];
        for (int i = 1; i < SESSION_SLOTS; ++i) {
            const SessionSlot* s = &g_Sessions[i];
            if (s->cached_at < slot->cached_at ||
                (s->cached_at == slot->cached_at && s->generation < slot->generation)) { /* Same tick */
                slot = &g_Sessions[i];
            }
        }
    }
    if (slot->used && _wcsicmp(slot->alias, alias) != 0) {
        conn_log(TRUE, slot->alias, L"Password forgotten to make room for another configuration's (%d are "
                                    L"remembered at most)", SESSION_SLOTS);
        session_wipe_slot_locked(slot);
    }
    SecureZeroMemory(slot, sizeof(*slot));
    slot->used       = TRUE;
    slot->generation = ++g_SessionGeneration;
    wcsncpy_s(slot->alias, MAX_PATH, alias, _TRUNCATE);
    slot->cached_at = GetTickCount64();
    wcsncpy_s(slot->password, SESSION_MAX_PASSWORD, password, _TRUNCATE);
    BOOL kept = CryptProtectMemory(slot->password, (DWORD)sizeof(slot->password), CRYPTPROTECTMEMORY_SAME_PROCESS);
    if (!kept) {
        DWORD err = GetLastError();
        SecureZeroMemory(slot, sizeof(*slot)); /* Never keep a plaintext password */
        listing_cache_forget(alias);           /* Nor what was read with it */
        log_write(L"Password for '%ls' not cached: CryptProtectMemory failed (Windows error %lu)", alias, err);
    }
    session_expire_locked(); /* Arms the timer for this password's expiry */
    ReleaseSRWLockExclusive(&g_SessionLock);
    return kept;
}

/* TRUE while a password is cached for `alias` */
static BOOL session_exists(const WCHAR* alias) {
    AcquireSRWLockExclusive(&g_SessionLock);
    session_expire_locked();
    BOOL found = session_find_locked(alias) != NULL;
    ReleaseSRWLockExclusive(&g_SessionLock);
    return found;
}

/*
 * PasswordTimeoutResetOnUse: rclone completed an operation with the cached password of `alias`
 * (generation from session_get; a password replaced meanwhile is left alone)
 */
static void session_touch(const WCHAR* alias, ULONGLONG generation) {
    AcquireSRWLockExclusive(&g_SessionLock);
    SessionSlot* slot = g_PasswordResetOnUse ? session_find_locked(alias) : NULL;
    if (slot && slot->generation == generation) {
        slot->cached_at = GetTickCount64();
        session_expire_locked(); /* Re-arms the timer for the later expiry */
    }
    ReleaseSRWLockExclusive(&g_SessionLock);
}

/*
 * Wipes the cached password of one configuration that rclone refused (or no longer needs), unless
 * another thread has replaced it with a verified one since session_get returned `generation`
 */
static void session_forget(const WCHAR* alias, ULONGLONG generation) {
    AcquireSRWLockExclusive(&g_SessionLock);
    SessionSlot* slot = session_find_locked(alias);
    if (slot && slot->generation == generation) session_wipe_slot_locked(slot);
    ReleaseSRWLockExclusive(&g_SessionLock);
}

/* Number of configurations with a password cached */
static unsigned cached_password_count(void) {
    unsigned n = 0;
    AcquireSRWLockExclusive(&g_SessionLock);
    session_expire_locked();
    for (int i = 0; g_Sessions && i < SESSION_SLOTS; ++i) {
        if (g_Sessions[i].used) n++;
    }
    ReleaseSRWLockExclusive(&g_SessionLock);
    return n;
}

/* Wipes every cached password from RAM, and every cached listing */
static void clear_password_session(void) {
    AcquireSRWLockExclusive(&g_SessionLock);
    InterlockedIncrement(&g_ForgetCount); /* A password typed before is not cached when proven after */
    if (g_Sessions) SecureZeroMemory(g_Sessions, sizeof(SessionSlot) * SESSION_SLOTS);
    listing_cache_clear();
    session_arm_timer_locked(0);
    ReleaseSRWLockExclusive(&g_SessionLock);
}

/*
 * Wipes and frees the password table (DLL unload). On FreeLibrary the expiry timer is stopped and
 * pending callbacks are cancelled or waited for, outside g_SessionLock (a running callback needs
 * it), before the code they would run is unmapped.
 *
 * At process exit Windows has already terminated every other thread, possibly one holding
 * g_SessionLock (an SRW lock has no owner to release it), so the lock is never waited for there:
 * the table holds ciphertext only and goes with the process; it is wiped if the lock is free.
 */
static void release_password_session(BOOL process_exit) {
    if (process_exit) {
        if (TryAcquireSRWLockExclusive(&g_SessionLock)) {
            if (g_Sessions) SecureZeroMemory(g_Sessions, g_SessionBytes);
            ReleaseSRWLockExclusive(&g_SessionLock);
        }
        return;
    }

    AcquireSRWLockExclusive(&g_SessionLock);
    g_SessionShuttingDown = TRUE;
    PTP_TIMER timer       = g_SessionTimer;
    g_SessionTimer        = NULL;
    if (timer) SetThreadpoolTimer(timer, NULL, 0, 0);
    ReleaseSRWLockExclusive(&g_SessionLock);

    if (timer) {
        WaitForThreadpoolTimerCallbacks(timer, TRUE);
        CloseThreadpoolTimer(timer);
    }

    AcquireSRWLockExclusive(&g_SessionLock);
    session_table_release_locked();
    listing_cache_clear();
    ReleaseSRWLockExclusive(&g_SessionLock);
}

/* ------------------------------------------------------------------------------------------ */
/* Listing cache                                                                              */
/* ------------------------------------------------------------------------------------------ */

/*
 * The folders listed last, for [Settings] ListingCacheSeconds:
 * - FsFindFirstW shows a folder entered again from here, without running rclone (a remote such
 *   as S3 may need a request per file to list a folder). Listing the same folder twice in a row
 *   is how Total Commander refreshes it (Ctrl+R, F2): that always runs rclone, so a refresh is
 *   never served from memory (see g_LastListed).
 * - Copying a file (FsGetFileW) knows from it that the name is a file - `rclone cat` of a folder
 *   would write every file below it into one - without asking rclone again; older entries, and
 *   every file not listed in a cached folder, are asked about with `rclone lsjson --stat`.
 * An entry belongs to the configuration file it was read from, so an alias the INI points
 * elsewhere does not show it. Entries of a configuration go with its password; FsDisconnectW and
 * the forget entry drop all. Folders with many entries are not kept, so the cache stays small.
 */
#define LISTING_CACHE_FOLDERS     16
#define LISTING_CACHE_MAX_ENTRIES 20000u /* A larger folder is not cached */

/*
 * In dwReserved1 (which Total Commander does not use) of a file that "<remote> [versions]" shows as
 * a folder: tells it from a folder of the remote
 */
#define HISTORY_FILE_MARK 0x53524556u

typedef struct {
    WCHAR* folder;           /* Heap: "\<alias>\<remote>[\...]", as Total Commander names it */
    WCHAR* config_path;      /* Heap: the alias's configuration file when it was read ("" for rclone's own) */
    WIN32_FIND_DATAW* items; /* Heap */
    size_t count;
    ULONGLONG listed_at;     /* GetTickCount64() */
    BOOL versions;           /* The folder of a file's versions ("<label> <name>", "latest <name>") */
} CachedFolder;

static CachedFolder g_ListingCache[LISTING_CACHE_FOLDERS];
static SRWLOCK      g_ListingLock      = SRWLOCK_INIT;
static ULONGLONG    g_ListingCacheMs   = CONFIG_DEFAULT_LISTING_CACHE_S * 1000ull;
static ULONGLONG    g_ListingGeneration = 0; /* Grows with every forget: a listing read before is not stored */
static WCHAR*       g_LastListed        = NULL; /* Heap: the path FsFindFirstW was asked for last */

static void cached_folder_free(CachedFolder* f) {
    free(f->folder);
    free(f->config_path);
    free(f->items);
    memset(f, 0, sizeof(*f));
}

/* TRUE when `folder` ("\<alias>..." ) lies in configuration `alias` */
static BOOL folder_in_alias(const WCHAR* folder, const WCHAR* alias) {
    size_t n = wcslen(alias);
    return folder[0] == L'\\' && _wcsnicmp(folder + 1, alias, n) == 0 && (folder[n + 1] == L'\\' || folder[n + 1] == L'\0');
}

static void listing_cache_forget(const WCHAR* alias) {
    AcquireSRWLockExclusive(&g_ListingLock);
    g_ListingGeneration++;
    for (int i = 0; i < LISTING_CACHE_FOLDERS; ++i) {
        if (g_ListingCache[i].folder && folder_in_alias(g_ListingCache[i].folder, alias)) {
            cached_folder_free(&g_ListingCache[i]);
        }
    }
    ReleaseSRWLockExclusive(&g_ListingLock);
}

static void type_cache_clear(void);

static void listing_cache_clear(void) {
    type_cache_clear();
    AcquireSRWLockExclusive(&g_ListingLock);
    g_ListingGeneration++;
    for (int i = 0; i < LISTING_CACHE_FOLDERS; ++i) cached_folder_free(&g_ListingCache[i]);
    free(g_LastListed);
    g_LastListed = NULL;
    ReleaseSRWLockExclusive(&g_ListingLock);
}

static ULONGLONG listing_cache_generation(void) {
    AcquireSRWLockShared(&g_ListingLock);
    ULONGLONG g = g_ListingGeneration;
    ReleaseSRWLockShared(&g_ListingLock);
    return g;
}

/* A heap copy of `folder` without trailing separators (how the cache names folders); NULL without memory */
static WCHAR* dup_folder_name(const WCHAR* folder) {
    size_t len = wcslen(folder);
    while (len > 1 && folder[len - 1] == L'\\') len--;
    WCHAR* name = (WCHAR*)malloc((len + 1) * sizeof(WCHAR));
    if (!name) return NULL;
    wmemcpy(name, folder, len);
    name[len] = L'\0';
    return name;
}

/*
 * Keeps a copy of a folder's listing read from `config_path` (trailing separators of `folder`
 * dropped, compared exactly as the lookups do), unless a password or listing was forgotten since
 * `generation`
 */
static void listing_cache_put(const WCHAR* folder, const WCHAR* config_path, const WIN32_FIND_DATAW* items, size_t count,
                              ULONGLONG generation, BOOL versions) {
    if (g_ListingCacheMs == 0 || count > LISTING_CACHE_MAX_ENTRIES) return;
    WCHAR* name            = dup_folder_name(folder);
    WCHAR* conf            = _wcsdup(config_path);
    WIN32_FIND_DATAW* copy = (WIN32_FIND_DATAW*)malloc((count ? count : 1) * sizeof(WIN32_FIND_DATAW));
    if (!name || !conf || !copy) {
        free(name);
        free(conf);
        free(copy);
        return;
    }
    if (count) memcpy(copy, items, count * sizeof(WIN32_FIND_DATAW));

    AcquireSRWLockExclusive(&g_ListingLock);
    if (generation != g_ListingGeneration) {
        ReleaseSRWLockExclusive(&g_ListingLock);
        free(name);
        free(conf);
        free(copy);
        return;
    }
    CachedFolder* slot = NULL;
    for (int i = 0; i < LISTING_CACHE_FOLDERS && !slot; ++i) {
        if (g_ListingCache[i].folder && wcscmp(g_ListingCache[i].folder, name) == 0) slot = &g_ListingCache[i];
    }
    for (int i = 0; i < LISTING_CACHE_FOLDERS && !slot; ++i) {
        if (!g_ListingCache[i].folder) slot = &g_ListingCache[i];
    }
    if (!slot) { /* The oldest makes room */
        slot = &g_ListingCache[0];
        for (int i = 1; i < LISTING_CACHE_FOLDERS; ++i) {
            if (g_ListingCache[i].listed_at < slot->listed_at) slot = &g_ListingCache[i];
        }
    }
    cached_folder_free(slot);
    slot->folder      = name;
    slot->config_path = conf;
    slot->items       = copy;
    slot->count     = count;
    slot->listed_at = GetTickCount64();
    slot->versions  = versions;
    ReleaseSRWLockExclusive(&g_ListingLock);
}

/*
 * The entry `name` of the cached listing of `folder` into *out, while the listing is fresh, and
 * (`versions` non-NULL) whether that is the folder of a file's versions. Names and folders compare
 * exactly: on most remotes "a.txt" and "A.txt" are two files. S3 and the like may also hold both a
 * file "a.txt" and files below "a.txt/": of those two entries it is the folder when `want_folder`,
 * else the file, as rclone given that path takes it.
 */
static BOOL listing_cache_find(const WCHAR* folder, const WCHAR* config_path, const WCHAR* name, BOOL want_folder,
                               WIN32_FIND_DATAW* out, BOOL* versions) {
    BOOL found = FALSE;
    AcquireSRWLockShared(&g_ListingLock);
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < LISTING_CACHE_FOLDERS && !found; ++i) {
        const CachedFolder* f = &g_ListingCache[i];
        if (!f->folder || wcscmp(f->folder, folder) != 0 || now - f->listed_at >= g_ListingCacheMs) continue;
        if (wcscmp(f->config_path, config_path) != 0) break;
        const WIN32_FIND_DATAW* item = NULL;
        BOOL wanted                  = FALSE;
        for (size_t k = 0; k < f->count && !wanted; ++k) {
            if (wcscmp(f->items[k].cFileName, name) != 0) continue;
            BOOL is_folder = (f->items[k].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                             f->items[k].dwReserved1 != HISTORY_FILE_MARK;
            wanted = is_folder == (want_folder != FALSE);
            if (!item || wanted) item = &f->items[k];
        }
        if (item) {
            *out  = *item;
            found = TRUE;
            if (versions) *versions = f->versions;
        }
        break; /* A folder is cached once */
    }
    ReleaseSRWLockShared(&g_ListingLock);
    return found;
}

/*
 * Records that FsFindFirstW was asked for `path` and tells whether it was asked for the same path
 * just before: Total Commander's way to refresh a folder (Ctrl+R, F2), which it does not announce
 * otherwise. With two panels in the plugin, a refresh right after the other panel was read counts
 * as entering the folder; a second Ctrl+R then reads it.
 */
static BOOL note_listed_again(const WCHAR* path) {
    WCHAR* name = dup_folder_name(path);
    AcquireSRWLockExclusive(&g_ListingLock);
    BOOL again = name && g_LastListed && wcscmp(g_LastListed, name) == 0;
    free(g_LastListed);
    g_LastListed = name;
    ReleaseSRWLockExclusive(&g_ListingLock);
    return again;
}

/*
 * A copy of the fresh cached listing of `folder` read from `config_path` (*out_items heap, freed by
 * the caller; NULL when empty) and its age; FALSE when there is none
 */
static BOOL listing_cache_take(const WCHAR* folder, const WCHAR* config_path, WIN32_FIND_DATAW** out_items,
                               size_t* out_count, ULONGLONG* out_age_ms) {
    *out_items = NULL;
    *out_count = 0;
    WCHAR* name = dup_folder_name(folder);
    if (!name) return FALSE;
    BOOL found = FALSE;
    AcquireSRWLockShared(&g_ListingLock);
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < LISTING_CACHE_FOLDERS; ++i) {
        const CachedFolder* f = &g_ListingCache[i];
        if (!f->folder || wcscmp(f->folder, name) != 0) continue;
        if (now - f->listed_at < g_ListingCacheMs && wcscmp(f->config_path, config_path) == 0) {
            WIN32_FIND_DATAW* copy = f->count ? (WIN32_FIND_DATAW*)malloc(f->count * sizeof(WIN32_FIND_DATAW)) : NULL;
            if (copy || f->count == 0) {
                if (copy) memcpy(copy, f->items, f->count * sizeof(WIN32_FIND_DATAW));
                *out_items  = copy;
                *out_count  = f->count;
                *out_age_ms = now - f->listed_at;
                found       = TRUE;
            }
        }
        break; /* A folder is cached once */
    }
    ReleaseSRWLockShared(&g_ListingLock);
    free(name);
    return found;
}

/* ------------------------------------------------------------------------------------------ */
/* Connection log                                                                             */
/* ------------------------------------------------------------------------------------------ */

/*
 * Total Commander's connection log ([Settings] ConnectionLog, on unless "no"). When a
 * configuration is first used, before its password is asked for (as an FTP plugin announces a
 * connection when it starts connecting, so that the log shows how it went), the plugin announces
 * one connection for all its configurations (LogProc MSGTYPE_CONNECT, "CONNECT \\", the WFX SDK's
 * root "for a single possible connection"): Total Commander then shows its FTP connections toolbar
 * with a log window, where passwords accepted, refused and forgotten, folders read by rclone and
 * files copied (MSGTYPE_TRANSFERCOMPLETE) are reported (MSGTYPE_DETAILS), and a Disconnect button,
 * which calls FsDisconnectW.
 *
 * Only Total Commander can end a connection, one per click of Disconnect, each time switching the
 * panel back to where it was before; logging MSGTYPE_DISCONNECT alone changes nothing. A single
 * connection therefore needs one click, whatever the number of configurations in use, and it is
 * announced only once until FsDisconnectW or FsInitW: a password that times out, and the forget
 * entry, leave it listed, and the next use of a configuration reuses it.
 *
 * LogProc is never called with a lock of the plugin held, nor from the password timer, whose
 * callbacks DLL unload waits for: such lines go through a thread-pool worker (conn_log deferred).
 */

/*
 * Set on the properties dialog's worker thread (props_job_thread): Total Commander's UI thread waits
 * for it without pumping messages, so it never calls LogProc itself (conn_log defers its lines).
 */
static _Thread_local BOOL t_BackgroundThread = FALSE;

/* Announces the connection unless ConnectionLog is off or it already is announced */
static void connection_announce(void) {
    if (t_BackgroundThread) return;
    if (!InterlockedCompareExchange(&g_ConnectionLogOn, 0, 0) || !g_LogProc) return;
    if (InterlockedExchange(&g_Connected, TRUE)) return;
    WCHAR text[] = L"CONNECT \\";
    g_LogProc(g_PluginNr, MSGTYPE_CONNECT, text);
}

/* A line in the connection log, while there is one */
static void report_status(const WCHAR* text) {
    tLogProcW log_proc = g_LogProc;
    if (log_proc && InterlockedCompareExchange(&g_Connected, 0, 0)) log_proc(g_PluginNr, MSGTYPE_DETAILS, (WCHAR*)text);
}

/* Logs a deferred line (heap copy) on a thread-pool worker, holding a reference to this DLL meanwhile */
static VOID CALLBACK report_worker(PTP_CALLBACK_INSTANCE instance, PVOID context) {
    WCHAR* text = (WCHAR*)context;
    report_status(text);
    free(text);
    HMODULE self = NULL;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(const void*)&g_SessionLock, &self)) {
        FreeLibraryWhenCallbackReturns(instance, self); /* The reference report_async() took */
    }
}

static void report_async(const WCHAR* text) {
    size_t len  = wcslen(text) + 1;
    WCHAR* copy = (WCHAR*)malloc(len * sizeof(WCHAR));
    if (!copy) return;
    wcscpy_s(copy, len, text);
    HMODULE self = NULL;
    /* Without a reference the DLL could be unmapped under the worker (being unloaded) */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(const void*)&g_SessionLock, &self)) {
        free(copy);
        return;
    }
    if (!TrySubmitThreadpoolCallback(report_worker, copy, NULL)) {
        FreeLibrary(self);
        free(copy);
    }
}

/*
 * "[<alias>] <message>" in the connection log, while there is one. `deferred` for callers holding
 * a lock or running in the password timer: a thread-pool worker logs it for them.
 */
static void conn_log(BOOL deferred, const WCHAR* alias, const WCHAR* format, ...) {
    if (!InterlockedCompareExchange(&g_Connected, 0, 0) || !g_LogProc) return;
    if (t_BackgroundThread) deferred = TRUE;
    /* Deferred lines come with the session lock held; during DLL unload no worker is started for them */
    if (deferred && g_SessionShuttingDown) return;
    WCHAR text[1024];
    int n = _snwprintf_s(text, _countof(text), _TRUNCATE, L"[%ls] ", alias);
    if (n < 0) return;
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(text + n, _countof(text) - (size_t)n, _TRUNCATE, format, args);
    va_end(args);
    if (deferred) {
        report_async(text);
    } else {
        report_status(text);
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Configuration and messages                                                                 */
/* ------------------------------------------------------------------------------------------ */

/* TRUE for a root entry name that is the forget command (also used to reserve such aliases) */
static BOOL is_forget_entry_name(const WCHAR* name) {
    return name && _wcsnicmp(name, FORGET_ENTRY_PREFIX, wcslen(FORGET_ENTRY_PREFIX)) == 0;
}

/* config_load() plus the settings the plugin applies globally */
static BOOL load_config(PluginConfig* cfg) {
    BOOL ok = config_load(cfg);
    apply_password_timeout(cfg->password_timeout_s, cfg->password_timeout_reset_on_use);
    AcquireSRWLockExclusive(&g_ListingLock);
    g_ListingCacheMs = (ULONGLONG)cfg->listing_cache_s * 1000ull;
    ReleaseSRWLockExclusive(&g_ListingLock);
    InterlockedExchange(&g_ConnectionLogOn, cfg->connection_log);
    return ok;
}

/* The Network Neighborhood root name: [Settings] RootName, or CONFIG_DEFAULT_ROOT_NAME */
static void load_root_name(WCHAR* out, size_t capacity) {
    PluginConfig cfg;
    load_config(&cfg);
    wcsncpy_s(out, capacity, cfg.root_name, _TRUNCATE);
    config_free(&cfg);
}

/* `name` in the ANSI code page into `ansi`; FALSE when it cannot hold every character (FsGetDefRootName is char*) */
static BOOL root_name_to_ansi(const WCHAR* name, char* ansi, int capacity) {
    BOOL lossy    = FALSE;
    BOOL utf8_acp = (GetACP() == CP_UTF8); /* lpUsedDefaultChar must be NULL for CP_UTF8 */
    int n = WideCharToMultiByte(CP_ACP, utf8_acp ? 0 : WC_NO_BEST_FIT_CHARS, name, -1, ansi, capacity, NULL,
                                utf8_acp ? NULL : &lossy);
    return n > 0 && !lossy;
}

/* Logs an important error and displays an OK message dialog in Total Commander */
static void report_plugin_error(const WCHAR* alias, const WCHAR* detail) {
    WCHAR msg[1024];
    const WCHAR* text = (detail && detail[0] != L'\0') ? detail : L"rclone failed.";
    if (alias && alias[0] != L'\0') {
        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"[%ls] %ls", alias, text);
    } else {
        wcsncpy_s(msg, _countof(msg), text, _TRUNCATE);
    }
    log_write(L"Error shown to the user: %ls", msg);
    if (g_LogProc) g_LogProc(g_PluginNr, MSGTYPE_IMPORTANTERROR, msg);
    if (g_RequestProc) {
        WCHAR unused[4] = {0};
        WCHAR title[MAX_PATH];
        load_root_name(title, _countof(title));
        g_RequestProc(g_PluginNr, RT_MsgOK, title, msg, unused, _countof(unused));
    }
}

/* Upper bound of rclone_describe_password() text (a few short phrases) */
#define PASSWORD_HINT_CHARS 384

/*
 * Asks for the password of the encrypted rclone configuration `alias` via Total Commander's
 * RequestProcW. `wrong_hint` is the rclone_describe_password() text of the password rclone just
 * refused (NULL or empty: none), shown so a stray space or line break can be spotted in a masked
 * field. FALSE when the dialog is cancelled or nothing is entered. Of the password only its length
 * is logged.
 */
static BOOL prompt_config_password(const WCHAR* alias, BOOL is_retry, const WCHAR* wrong_hint, WCHAR* out_pwd,
                                   size_t cap) {
    if (!g_RequestProc || !alias || alias[0] == L'\0' || cap == 0) return FALSE;

    WCHAR prompt_text[MAX_PATH + PASSWORD_HINT_CHARS + 128];
    if (is_retry && wrong_hint && wrong_hint[0] != L'\0') {
        _snwprintf_s(prompt_text, _countof(prompt_text), _TRUNCATE,
                     L"Wrong password. Note: the password you entered %ls. Enter the password of the rclone "
                     L"configuration '%ls':",
                     wrong_hint, alias);
    } else {
        _snwprintf_s(prompt_text, _countof(prompt_text), _TRUNCATE,
                     is_retry ? L"Wrong password. Enter the password of the rclone configuration '%ls':"
                              : L"The rclone configuration '%ls' is encrypted. Enter its password:",
                     alias);
    }

    /*
     * The alias in the window title lets password managers that pick an entry by the title of the
     * active window (KeePassXC Auto-Type, KeePass) offer the right password
     */
    WCHAR title[MAX_PATH + 64];
    _snwprintf_s(title, _countof(title), _TRUNCATE, L"%ls - rclone config password", alias);

    out_pwd[0] = L'\0'; /* RequestProc shows ReturnedText as the default value */
    BOOL accepted = g_RequestProc(g_PluginNr, RT_Password, title, prompt_text, out_pwd, (int)cap);
    out_pwd[cap - 1] = L'\0';
    if (!accepted || out_pwd[0] == L'\0') {
        log_write(L"Password prompt for '%ls'%ls: %ls", alias, is_retry ? L" (retry)" : L"",
                  accepted ? L"empty password, treated as cancel" : L"cancelled");
        SecureZeroMemory(out_pwd, cap * sizeof(WCHAR));
        return FALSE;
    }
    WCHAR hint[PASSWORD_HINT_CHARS];
    BOOL odd = rclone_describe_password(out_pwd, hint, _countof(hint));
    log_write(L"Password prompt for '%ls'%ls: %u characters entered%ls%ls", alias, is_retry ? L" (retry)" : L"",
              (unsigned)wcslen(out_pwd), odd ? L"; the password " : L"", odd ? hint : L"");
    return TRUE;
}

/* What the cancellation poll knows: the path shown in Total Commander's progress dialog */
typedef struct {
    const WCHAR* virtual_path;
    const WCHAR* alias;
} WfxCancelContext;

/*
 * Polled every ~100 ms while rclone runs; returns TRUE if the user pressed ESC in Total Commander.
 * Total Commander ignores ProgressProc calls during the first 5 seconds of a directory change and
 * only then shows a progress dialog, so fast listings never flicker. 0 % = indeterminate.
 */
static BOOL wfx_cancel_callback(void* user_data) {
    if (!g_ProgressProc) return FALSE;
    const WfxCancelContext* ctx = (const WfxCancelContext*)user_data;
    WCHAR* src = (ctx && ctx->virtual_path) ? (WCHAR*)ctx->virtual_path : L"\\";
    WCHAR* dst = (ctx && ctx->alias) ? (WCHAR*)ctx->alias : L"";
    return g_ProgressProc(g_PluginNr, src, dst, 0) != 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Paths                                                                                      */
/* ------------------------------------------------------------------------------------------ */

typedef enum {
    WFX_PATH_ROOT = 0, /* "\" -> the configurations */
    WFX_PATH_CONFIG,   /* "\<alias>" -> the remotes of a configuration */
    WFX_PATH_REMOTE,   /* "\<alias>\<remote>[\...]" -> a folder or file on a remote */
    WFX_PATH_INVALID
} WfxPathLevel;

typedef struct {
    WfxPathLevel level;
    WCHAR alias[MAX_PATH];
    WCHAR remote[MAX_PATH];                    /* The remote's name, without an "as of" label */
    WCHAR remote_folder[MAX_PATH];             /* The component as written: "<remote>[ [<label>]]" */
    WCHAR version_at[RCLONE_VERSION_AT_CHARS]; /* "<remote> [<label>]": the label's time for rclone; "": now */
    ULONGLONG as_of_ticks;                     /* The label's instant (FILETIME ticks, UTC), when version_at is set */
    int as_of_offset;                          /* Its zone: written, else the local one then (minutes east of UTC) */
    BOOL deleted;                              /* "<remote> [deleted]": the files deleted from each folder */
    BOOL history;                              /* "<remote> [versions]": the files that have earlier versions */
    const WCHAR* subpath; /* Below the remote: L"" or "\..." (points into the caller's path) */
} WfxParsedPath;

/*
 * A remote shown as of an earlier time is the folder "<remote> [<label>]", the label
 * "YYYY-MM-DD HH.MM.SS[.mmm] +HHMM" (timestamp_parse_label, strict): to the millisecond S3 and B2
 * record, and with the zone, so that the hour a clock is put back names one instant. Without the
 * zone (typed) it is local time. No ':' (no file name may hold one). rclone allows no '[' in a
 * remote name, so the label cannot be part of one.
 */
#define AS_OF_LABEL_CHARS 40 /* "YYYY-MM-DD HH:MM:SS.mmm +HH:MM" and room */
/* "YYYY-MM-DD HH.MM.SS.mmm +HHMM": the label of a version (timestamp_format_label, TIMESTAMP_LABEL_MS) */
#define VERSION_LABEL_LEN 29
/* The latest version of a file in the folder of its versions: "latest <name>" */
#define VERSION_LATEST L"latest"
/* A deletion marker there (S3): "<version label> (deleted) <name>" */
#define VERSION_DELETED L"(deleted)"
/*
 * "<remote> [deleted]": the remote's folders with only the files deleted from them (an S3 or B2
 * remote that lists versions): each as its latest earlier version, dated when it was deleted
 */
#define DELETED_LABEL L"deleted"
/*
 * "<remote> [versions]": the remote's folders with only the files that have earlier versions, also
 * deleted ones: each shown as a folder, the folder of its versions, and marked (HISTORY_FILE_MARK)
 */
#define HISTORY_LABEL L"versions"
/*
 * The files the plugin makes itself, marked likewise in the cached listing: in a folder of
 * "<remote> [versions]" every version of its files, in one of "<remote> [deleted]" its deleted files,
 * and in a configuration's folder its remotes. Not shown where the remote has an entry of that name.
 */
#define VERSIONS_CSV_NAME L"versions.csv"
#define DELETED_CSV_NAME  L"deleted.csv"
#define REMOTES_CSV_NAME  L"remotes.csv"
#define MADE_FILE_MARK    0x45444D46u

static ULONGLONG filetime_ticks(const FILETIME* ft) {
    return ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
}

/* The zone offset (minutes east of UTC) of local time at `utc_ticks`; 0 when Windows cannot tell */
static int local_offset_at(ULONGLONG utc_ticks) {
    ULONGLONG whole = utc_ticks - utc_ticks % 10000000ULL;
    FILETIME ft     = {(DWORD)(whole & 0xFFFFFFFFULL), (DWORD)(whole >> 32)};
    FILETIME local_ft = {0, 0}; /* Filled by calls: MSVC's C4701 cannot tell */
    SYSTEMTIME utc = {0}, local = {0};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(NULL, &utc, &local) ||
        !SystemTimeToFileTime(&local, &local_ft)) {
        return 0;
    }
    return (int)(((LONGLONG)filetime_ticks(&local_ft) - (LONGLONG)whole) / 600000000LL);
}

/*
 * The text of a label (ASCII only, at most 63 characters) as an instant: *ticks UTC, *offset its
 * zone (written, else local); local time without a zone is placed by Windows' rules for the zone
 */
static BOOL parse_label(const WCHAR* text, size_t len, BOOL strict, ULONGLONG* ticks, int* offset) {
    char ascii[64];
    if (len >= sizeof(ascii)) return FALSE;
    for (size_t i = 0; i < len; ++i) {
        if (text[i] == 0 || text[i] > 0x7E) return FALSE;
        ascii[i] = (char)text[i];
    }
    Timestamp t;
    if (!timestamp_parse_label(ascii, len, strict ? 1 : 0, &t)) return FALSE;
    if (t.has_zone) {
        *ticks  = t.utc_ticks;
        *offset = t.offset_minutes;
        return TRUE;
    }
    SYSTEMTIME local = {(WORD)t.year, (WORD)t.month, 0, (WORD)t.day, (WORD)t.hour, (WORD)t.minute, (WORD)t.second, 0};
    SYSTEMTIME utc = {0};
    FILETIME ft    = {0, 0};
    if (!TzSpecificLocalTimeToSystemTime(NULL, &local, &utc) || !SystemTimeToFileTime(&utc, &ft)) return FALSE;
    *ticks  = filetime_ticks(&ft) + (ULONGLONG)(t.nanosecond / 1000000u) * TIMESTAMP_TICKS_PER_MS;
    *offset = local_offset_at(*ticks);
    char check[32];
    return timestamp_format_rclone(*ticks, check, sizeof(check)) != 0; /* 1970 to 9999 in UTC too */
}

/* The instant as a label (TIMESTAMP_LABEL_* `style`) into `out`; "" when it cannot be written */
static void format_label(ULONGLONG ticks, int offset, int style, WCHAR* out, size_t cap) {
    char ascii[AS_OF_LABEL_CHARS];
    size_t n = timestamp_format_label(ticks, offset, style, ascii, sizeof(ascii));
    if (n == 0 || n >= cap) n = 0;
    for (size_t i = 0; i < n; ++i) out[i] = (WCHAR)ascii[i];
    if (cap > 0) out[n] = L'\0';
}

/* The instant for --s3-version-at (timestamp_format_rclone); FALSE when it cannot be written */
static BOOL format_version_at(ULONGLONG ticks, WCHAR* out, size_t cap) {
    char ascii[RCLONE_VERSION_AT_CHARS];
    size_t n = timestamp_format_rclone(ticks, ascii, sizeof(ascii));
    if (n == 0 || n >= cap) return FALSE;
    for (size_t i = 0; i <= n; ++i) out[i] = (WCHAR)ascii[i];
    return TRUE;
}

/* Splits "<remote> [<label>]" in out->remote; FALSE for a label that is no time (no such folder) */
static BOOL split_as_of(WfxParsedPath* out) {
    wcscpy_s(out->remote_folder, _countof(out->remote_folder), out->remote);
    size_t len = wcslen(out->remote);
    if (len == 0 || out->remote[len - 1] != L']') return TRUE;
    WCHAR* open = wcsrchr(out->remote, L'[');
    if (!open || open == out->remote || open[-1] != L' ') return FALSE;
    if (wcscmp(open + 1, DELETED_LABEL L"]") == 0) {
        out->deleted = TRUE;
        open[-1]     = L'\0';
        return TRUE;
    }
    if (wcscmp(open + 1, HISTORY_LABEL L"]") == 0) {
        out->history = TRUE;
        open[-1]     = L'\0';
        return TRUE;
    }
    if (!parse_label(open + 1, (size_t)(out->remote + len - 1 - (open + 1)), TRUE, &out->as_of_ticks,
                     &out->as_of_offset) ||
        !format_version_at(out->as_of_ticks, out->version_at, _countof(out->version_at))) {
        return FALSE;
    }
    open[-1] = L'\0';
    return TRUE;
}

/*
 * Whether `item` (`item_len` characters) names a version of the file `file` in the folder of its
 * versions: "latest <file>" (*ticks 0), "<version label> <file>" (*ticks its time, UTC) or
 * "<version label> (deleted) <file>" (*marker TRUE: a deletion marker)
 */
static BOOL version_item(const WCHAR* item, size_t item_len, const WCHAR* file, size_t file_len, ULONGLONG* ticks,
                         BOOL* marker) {
    *ticks             = 0;
    *marker            = FALSE;
    size_t latest_len  = wcslen(VERSION_LATEST);
    if (item_len == latest_len + 1 + file_len && wcsncmp(item, VERSION_LATEST, latest_len) == 0 &&
        item[latest_len] == L' ' && wcsncmp(item + latest_len + 1, file, file_len) == 0) {
        return TRUE;
    }
    size_t deleted_len = wcslen(VERSION_DELETED);
    size_t name_at     = VERSION_LABEL_LEN + 1;
    if (item_len == name_at + deleted_len + 1 + file_len && wcsncmp(item + name_at, VERSION_DELETED, deleted_len) == 0 &&
        item[name_at + deleted_len] == L' ') {
        *marker = TRUE;
        name_at += deleted_len + 1;
    }
    int offset = 0;
    BOOL ok    = item_len == name_at + file_len && item[VERSION_LABEL_LEN] == L' ' &&
              wcsncmp(item + name_at, file, file_len) == 0 && item[VERSION_LABEL_LEN - 6] == L' ' &&
              parse_label(item, VERSION_LABEL_LEN, TRUE, ticks, &offset) && *ticks != 0;
    if (!ok) *marker = FALSE;
    return ok;
}

/*
 * A heap copy of the path `path` without trailing separators and cut before its last component,
 * which *last points to (in the same block, after the terminator); NULL without memory or a
 * component. Free the returned block only.
 */
static WCHAR* split_last(const WCHAR* path, const WCHAR** last) {
    size_t len = wcslen(path);
    while (len > 0 && path[len - 1] == L'\\') len--;
    size_t start = len;
    while (start > 0 && path[start - 1] != L'\\') start--;
    if (start == 0 || start == len) return NULL;
    WCHAR* copy = (WCHAR*)malloc((len + 1) * sizeof(WCHAR));
    if (!copy) return NULL;
    wmemcpy(copy, path, len);
    copy[len]       = L'\0';
    copy[start - 1] = L'\0';
    *last           = copy + start;
    return copy;
}

/*
 * A name in the folder of a file's versions, "<file>\<version label> <file>" or "...\latest <file>"
 * (FsGetFileW, show_as_of): what it may be, before the listing or rclone tells
 */
typedef struct {
    BOOL candidate;     /* The name is that of a version of the folder's name */
    BOOL marker;        /* ...of a deletion marker */
    ULONGLONG ticks;    /* The version's time (UTC); 0: the latest */
    WCHAR* file_path;   /* Heap: the TC path of the file itself (`path` without its last component) */
    WCHAR* parent_path; /* Heap: the folder holding the file */
    const WCHAR* name;  /* The last component: points into file_path's block */
    BOOL listed;        /* The name is in the cached listing of file_path */
    BOOL in_versions;   /* ...which is the folder of the file's versions */
    WIN32_FIND_DATAW item; /* The listed entry, when `listed` */
} VersionName;

static void version_name_free(VersionName* v) {
    free(v->file_path);
    free(v->parent_path);
    memset(v, 0, sizeof(*v));
}

/* Fills `v` for the Total Commander path `path` of an entry below a remote */
static void version_name_of(const WCHAR* path, const WCHAR* config_path, VersionName* v) {
    memset(v, 0, sizeof(*v));
    const WCHAR* file = NULL;
    v->file_path      = split_last(path, &v->name);
    if (!v->file_path) return;
    v->parent_path = split_last(v->file_path, &file);
    if (!v->parent_path) return;
    v->candidate = version_item(v->name, wcslen(v->name), file, wcslen(file), &v->ticks, &v->marker);
    v->listed    = listing_cache_find(v->file_path, config_path, v->name, FALSE, &v->item, &v->in_versions);
}

/* Copies the next component of *p (skipping separators) into out; FALSE when there is none or it is too long */
static BOOL next_component(const WCHAR** p, WCHAR* out, size_t cap) {
    const WCHAR* s = *p;
    while (*s == L'\\') s++;
    const WCHAR* start = s;
    while (*s != L'\0' && *s != L'\\') s++;
    size_t len = (size_t)(s - start);
    if (len == 0 || len >= cap) return FALSE;
    wmemcpy(out, start, len);
    out[len] = L'\0';
    *p       = s;
    return TRUE;
}

static BOOL parse_wfx_path(const WCHAR* path, WfxParsedPath* out) {
    memset(out, 0, sizeof(*out));
    out->level   = WFX_PATH_INVALID;
    out->subpath = L"";
    if (!path) return FALSE;
    const WCHAR* p = path;
    while (*p == L'\\') p++;
    if (*p == L'\0') {
        out->level = WFX_PATH_ROOT;
        return TRUE;
    }
    if (!next_component(&p, out->alias, MAX_PATH)) return FALSE;
    while (*p == L'\\') p++;
    if (*p == L'\0') {
        out->level = WFX_PATH_CONFIG;
        return TRUE;
    }
    if (!next_component(&p, out->remote, MAX_PATH) || !split_as_of(out)) return FALSE;
    out->subpath = p; /* L"" or the separator before the next component */
    out->level   = WFX_PATH_REMOTE;
    return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* Running rclone with the configuration password                                             */
/* ------------------------------------------------------------------------------------------ */

/* Maps an RcloneResult failure to a Win32 error code and tells the user if needed */
static void handle_rclone_failure(RcloneResult res, const WCHAR* alias, const WCHAR* err_msg) {
    const WCHAR* msg = (err_msg && err_msg[0] != L'\0') ? err_msg : NULL;
    switch (res) {
        case RCLONE_ERR_PATH_NOT_FOUND:
            SetLastError(ERROR_PATH_NOT_FOUND);
            break;
        case RCLONE_ERR_CANCELLED:
            SetLastError(ERROR_CANCELLED);
            break;
        case RCLONE_ERR_OUT_OF_MEMORY:
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            break;
        case RCLONE_ERR_INVALID_ARG:
            SetLastError(ERROR_INVALID_NAME);
            break;
        case RCLONE_ERR_WRONG_PASSWORD:
            report_plugin_error(alias, msg ? msg : L"Wrong configuration password.");
            SetLastError(ERROR_ACCESS_DENIED);
            break;
        case RCLONE_ERR_PASSWORD_NEEDED:
            report_plugin_error(alias, L"The rclone configuration is encrypted and no password was given.");
            SetLastError(ERROR_ACCESS_DENIED);
            break;
        case RCLONE_ERR_SPAWN_FAILED:
            report_plugin_error(alias, msg ? msg : L"rclone.exe could not be started.");
            SetLastError(ERROR_FILE_NOT_FOUND);
            break;
        case RCLONE_ERR_TIMEOUT:
            report_plugin_error(alias, L"rclone did not finish in time.");
            SetLastError(ERROR_TIMEOUT);
            break;
        case RCLONE_ERR_JSON_PARSE:
            report_plugin_error(alias, L"rclone printed something the plugin does not understand.");
            SetLastError(ERROR_GEN_FAILURE);
            break;
        default:
            report_plugin_error(alias, msg);
            SetLastError(ERROR_GEN_FAILURE);
            break;
    }
}

/*
 * The version of the rclone.exe last checked, identified by its path, size and time, so that it is
 * asked once per file rather than before every listing, and again when the file is replaced
 */
static SRWLOCK g_VersionLock = SRWLOCK_INIT;
static struct {
    WCHAR path[CONFIG_MAX_PATH];
    ULONGLONG size, written;
    unsigned version; /* RCLONE_VERSION(), or VERSION_UNREADABLE */
} g_CheckedVersion;

#define VERSION_UNREADABLE 1u /* `rclone version` printed no "rclone vX.Y.Z" */

/*
 * Why `rclone_exe` cannot be used: a version older than RCLONE_MIN_VERSION, or a program that does
 * not report its version as rclone does or does not answer in time (fail closed). Empty when it is
 * recent enough, and when `rclone version` failed otherwise (the operation itself then reports why).
 * FALSE when the user cancelled the check (`cancel`: the paths shown while it runs).
 */
static BOOL rclone_version_problem(const WCHAR* rclone_exe, WfxCancelContext* cancel, WCHAR* problem, size_t cap) {
    problem[0] = L'\0';
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!GetFileAttributesExW(rclone_exe, GetFileExInfoStandard, &attr)) return TRUE;
    ULONGLONG size    = ((ULONGLONG)attr.nFileSizeHigh << 32) | attr.nFileSizeLow;
    ULONGLONG written = ((ULONGLONG)attr.ftLastWriteTime.dwHighDateTime << 32) | attr.ftLastWriteTime.dwLowDateTime;
    unsigned version  = 0;
    AcquireSRWLockShared(&g_VersionLock);
    if (_wcsicmp(g_CheckedVersion.path, rclone_exe) == 0 && g_CheckedVersion.size == size &&
        g_CheckedVersion.written == written) {
        version = g_CheckedVersion.version;
    }
    ReleaseSRWLockShared(&g_VersionLock);

    if (version == 0) {
        RcloneExecOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.timeout_ms  = VERSION_TIMEOUT_MS;
        opts.cancel_proc = wfx_cancel_callback;
        opts.cancel_ctx  = cancel;
        WCHAR err[512];
        RcloneResult res = rclone_read_version(rclone_exe, &opts, &version, err, _countof(err));
        if (res == RCLONE_ERR_JSON_PARSE) {
            log_write(L"%ls reports no rclone version (it printed: %ls)", rclone_exe, err);
            version = VERSION_UNREADABLE;
        } else if (res == RCLONE_ERR_CANCELLED) {
            log_write(L"Version check of %ls cancelled", rclone_exe);
            return FALSE;
        } else if (res == RCLONE_ERR_TIMEOUT) {
            /* Not remembered: a virus scanner or a slow disk may have held it up only this time */
            _snwprintf_s(problem, cap, _TRUNCATE,
                         L"%ls did not report its version within %u seconds. Check that it is a working rclone.exe.",
                         rclone_exe, VERSION_TIMEOUT_MS / 1000u);
            return TRUE;
        } else if (res != RCLONE_OK) {
            log_write(L"Version of %ls not known (%ls): not checked", rclone_exe, err);
            return TRUE;
        } else {
            log_write(L"%ls is rclone %u.%u.%u", rclone_exe, version / 1000000u, version / 1000u % 1000u,
                      version % 1000u);
        }
        AcquireSRWLockExclusive(&g_VersionLock);
        wcsncpy_s(g_CheckedVersion.path, CONFIG_MAX_PATH, rclone_exe, _TRUNCATE);
        g_CheckedVersion.size    = size;
        g_CheckedVersion.written = written;
        g_CheckedVersion.version = version;
        ReleaseSRWLockExclusive(&g_VersionLock);
    }
    if (version == VERSION_UNREADABLE) {
        _snwprintf_s(problem, cap, _TRUNCATE,
                     L"%ls does not report its version as rclone does. The plugin needs rclone "
                     RCLONE_MIN_VERSION_TEXT L" or newer (https://rclone.org/downloads/).",
                     rclone_exe);
    } else if (version < RCLONE_MIN_VERSION) {
        _snwprintf_s(problem, cap, _TRUNCATE,
                     L"%ls is rclone %u.%u.%u. The plugin needs rclone " RCLONE_MIN_VERSION_TEXT L" or newer, "
                     L"which lists remotes as JSON. Please update rclone (https://rclone.org/downloads/).",
                     rclone_exe, version / 1000000u, version / 1000u % 1000u, version % 1000u);
    }
    return TRUE;
}

typedef enum {
    CONFIG_USABLE,
    CONFIG_UNUSABLE, /* The user was told why */
    CONFIG_CANCELLED /* ESC while rclone's version was read */
} ConfigCheck;

/*
 * CONFIG_USABLE when rclone.exe was found, the configuration's settings are usable and rclone is
 * recent enough; otherwise shows the reason before any password prompt. `path` is what Total
 * Commander asked for, shown while rclone's version is read.
 */
static ConfigCheck check_config(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* path) {
    if (!config_is_absolute_path(cfg->rclone_path)) {
        report_plugin_error(entry->alias, cfg->rclone_path_error[0] != L'\0' ? cfg->rclone_path_error
                                                                             : L"rclone.exe not found.");
        return CONFIG_UNUSABLE;
    }
    if (entry->settings_error[0] != L'\0') { /* Before rclone is started at all */
        report_plugin_error(entry->alias, entry->settings_error);
        return CONFIG_UNUSABLE;
    }
    WCHAR problem[CONFIG_MAX_PATH + 256];
    WfxCancelContext cancel = {path, entry->alias};
    if (!rclone_version_problem(cfg->rclone_path, &cancel, problem, _countof(problem))) return CONFIG_CANCELLED;
    if (problem[0] != L'\0') {
        report_plugin_error(entry->alias, problem);
        return CONFIG_UNUSABLE;
    }
    return CONFIG_USABLE;
}

/* One operation on a configuration, run by run_with_password() */
typedef struct {
    const PluginConfig* cfg;
    const RcloneConfigEntry* entry;
    const RcloneAccess* access;
    const RcloneExecOptions* exec;
    WCHAR* err;
    size_t err_cap;
} ConfigCall;

typedef RcloneResult (*ConfigOperation)(const ConfigCall* call, void* ctx);

/*
 * TRUE when rclone demonstrably read the configuration: it decrypts it before anything else, so
 * any of these outcomes proves a password right. A failure that may come before (ESC, a timeout,
 * a failure to start, a local write error, or anything rclone reports) leaves a password uncached.
 */
static BOOL password_proven(RcloneResult res) {
    return res == RCLONE_OK || res == RCLONE_ERR_PATH_NOT_FOUND || res == RCLONE_ERR_NOT_A_FILE ||
           res == RCLONE_ERR_JSON_PARSE || res == RCLONE_ERR_TOO_MANY;
}

/*
 * The [Config: <alias>] settings for a run on `remote` (NULL: the configuration itself), as of
 * `version_at` (NULL or "": now)
 */
static void options_for_remote(const RcloneConfigEntry* entry, const WCHAR* remote, const WCHAR* version_at,
                               RcloneOptions* out) {
    memset(out, 0, sizeof(*out));
    out->server_modtime       = config_remote_matches(entry->server_modtime, remote);
    out->no_modtime           = config_remote_matches(entry->no_modtime, remote);
    out->connect_timeout_s    = entry->connect_timeout_s;
    out->low_level_retries    = entry->low_level_retries;
    out->drive_skip_gdocs     = entry->drive_skip_gdocs;
    out->drive_skip_shortcuts = entry->drive_skip_shortcuts;
    out->drive_shared_with_me = entry->drive_shared_with_me;
    out->drive_trashed_only   = entry->drive_trashed_only;
    wcscpy_s(out->drive_export_formats, _countof(out->drive_export_formats), entry->drive_export_formats);
    if (version_at) wcsncpy_s(out->version_at, _countof(out->version_at), version_at, _TRUNCATE);
}

/*
 * Runs `op` on `remote` (NULL: the configuration itself) with the configuration's password and
 * the settings of options_for_remote():
 * - PasswordCommand: given to rclone, which runs it (RCLONE_PASSWORD_COMMAND); never prompted for;
 * - otherwise the password cached for the configuration, if any; without one rclone first runs with
 *   none, as most configurations are not encrypted, and only when it answers that it needs one is
 *   the user asked, up to MAX_PASSWORD_ATTEMPTS times while rclone refuses it.
 * A typed password is cached once rclone proved it right (password_proven), and a cached one that
 * rclone refuses is forgotten. Returns
 * RCLONE_ERR_CANCELLED when the user cancels the prompt or enters nothing. Without `may_prompt`
 * (a worker thread of a dialog) nobody is asked: RCLONE_ERR_PASSWORD_NEEDED instead.
 */
static RcloneResult run_with_password_ex(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* remote,
                                         const WCHAR* version_at, const RcloneExecOptions* exec, ConfigOperation op,
                                         void* ctx, BOOL may_prompt, WCHAR* err_msg, size_t err_cap) {
    WCHAR password[SESSION_MAX_PASSWORD]; /* Local copy, wiped before returning */
    WCHAR wrong_hint[PASSWORD_HINT_CHARS] = {0};
    ULONGLONG generation = 0;
    RcloneOptions options;
    options_for_remote(entry, remote, version_at, &options);
    RcloneAccess access  = {entry->path, NULL, NULL, &options};
    ConfigCall call      = {cfg, entry, &access, exec, err_msg, err_cap};
    RcloneResult res;
    err_msg[0] = L'\0';
    /* As an FTP plugin announces a connection when it starts connecting: the log then shows how it went */
    connection_announce();

    if (entry->password_command[0] != L'\0') {
        access.password_command = entry->password_command;
        res = op(&call, ctx);
        if (res == RCLONE_ERR_WRONG_PASSWORD) conn_log(FALSE, entry->alias, L"The password command's password was refused");
        return res;
    }

    LONG forget_count = InterlockedCompareExchange(&g_ForgetCount, 0, 0);
    BOOL from_cache   = session_get(entry->alias, password, &generation);
    BOOL typed        = FALSE;
    access.password = from_cache ? password : NULL;
    res = op(&call, ctx);
    for (int attempt = 0;; ++attempt) {
        if (res == RCLONE_ERR_WRONG_PASSWORD && (from_cache || typed)) {
            if (from_cache) {
                session_forget(entry->alias, generation);
                from_cache = FALSE;
                conn_log(FALSE, entry->alias, L"The remembered password was refused by rclone and forgotten");
            } else {
                conn_log(FALSE, entry->alias, L"Password refused by rclone");
            }
            rclone_describe_password(password, wrong_hint, _countof(wrong_hint));
        } else if (res != RCLONE_ERR_PASSWORD_NEEDED) {
            break;
        }
        SecureZeroMemory(password, sizeof(password));
        if (attempt >= MAX_PASSWORD_ATTEMPTS || !may_prompt) break;
        if (!prompt_config_password(entry->alias, typed, wrong_hint, password, _countof(password))) {
            SecureZeroMemory(password, sizeof(password));
            return RCLONE_ERR_CANCELLED;
        }
        typed           = TRUE;
        access.password = password;
        err_msg[0]      = L'\0';
        res = op(&call, ctx);
    }

    if (password_proven(res)) {
        if (from_cache) {
            session_touch(entry->alias, generation);
        } else if (typed && InterlockedCompareExchange(&g_ForgetCount, 0, 0) == forget_count) {
            /* Not after the user said to forget passwords while rclone was still checking this one */
            if (session_put(entry->alias, password)) conn_log(FALSE, entry->alias, L"Password accepted");
        }
    }
    SecureZeroMemory(password, sizeof(password));
    return res;
}

static RcloneResult run_with_password(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* remote,
                                      const WCHAR* version_at, const RcloneExecOptions* exec, ConfigOperation op,
                                      void* ctx, WCHAR* err_msg, size_t err_cap) {
    return run_with_password_ex(cfg, entry, remote, version_at, exec, op, ctx, TRUE, err_msg, err_cap);
}

/* ------------------------------------------------------------------------------------------ */
/* A remote as of an earlier time (rclone --s3-version-at, --b2-version-at)                    */
/* ------------------------------------------------------------------------------------------ */

/*
 * The types of remotes (listremotes --json) looked up for VersionAt's default, per configuration
 * file and remote, so that entering a remote as of a time does not run rclone once more each time;
 * for an alias, those of the remote it leads to. Dropped with the listings.
 */
#define TYPE_CACHE_SLOTS 16

typedef struct {
    WCHAR type[RCLONE_WORD_CHARS]; /* "s3", "b2", "crypt"...; "alias" only when what it leads to is not known */
    BOOL alias;                    /* The type is that of the remote an alias leads to */
    WCHAR name[MAX_PATH];          /* That remote's name, "": defined on the fly */
    WCHAR bucket[MAX_PATH];        /* The bucket such an alias starts in, "": none; of a crypt remote, below */
    /*
     * A crypt remote, or an alias of one, that stores on S3 or B2: `type` is that of the remote it
     * stores on, `store` its name ("": defined on the fly) and `bucket` the bucket there, "" when it
     * is not known or chosen by the (encrypted) names at the root. rclone decrypts versions too.
     */
    BOOL crypt;
    WCHAR store[MAX_PATH];
} RemoteType;

static SRWLOCK g_TypeLock = SRWLOCK_INIT;
static struct {
    WCHAR* key; /* "<configuration file>\n<remote>" */
    RemoteType type;
} g_TypeCache[TYPE_CACHE_SLOTS];
static unsigned g_TypeNext;

static WCHAR* type_key(const WCHAR* config_path, const WCHAR* remote) {
    size_t chars = wcslen(config_path) + wcslen(remote) + 2;
    WCHAR* key   = (WCHAR*)malloc(chars * sizeof(WCHAR));
    if (key) _snwprintf_s(key, chars, _TRUNCATE, L"%ls\n%ls", config_path, remote);
    return key;
}

static BOOL type_cache_get(const WCHAR* config_path, const WCHAR* remote, RemoteType* type) {
    WCHAR* key = type_key(config_path, remote);
    BOOL found = FALSE;
    if (!key) return FALSE;
    AcquireSRWLockShared(&g_TypeLock);
    for (unsigned i = 0; i < TYPE_CACHE_SLOTS && !found; ++i) {
        if (g_TypeCache[i].key && wcscmp(g_TypeCache[i].key, key) == 0) {
            *type = g_TypeCache[i].type;
            found = TRUE;
        }
    }
    ReleaseSRWLockShared(&g_TypeLock);
    free(key);
    return found;
}

static void type_cache_put(const WCHAR* config_path, const WCHAR* remote, const RemoteType* type) {
    WCHAR* key = type_key(config_path, remote);
    if (!key) return;
    AcquireSRWLockExclusive(&g_TypeLock);
    unsigned slot = g_TypeNext++ % TYPE_CACHE_SLOTS;
    free(g_TypeCache[slot].key);
    g_TypeCache[slot].key  = key;
    g_TypeCache[slot].type = *type;
    ReleaseSRWLockExclusive(&g_TypeLock);
}

static void type_cache_clear(void) {
    AcquireSRWLockExclusive(&g_TypeLock);
    for (unsigned i = 0; i < TYPE_CACHE_SLOTS; ++i) {
        free(g_TypeCache[i].key);
        g_TypeCache[i].key = NULL;
    }
    ReleaseSRWLockExclusive(&g_TypeLock);
}

/* TRUE for the remote types rclone shows as of a time by itself */
static BOOL type_keeps_versions(const WCHAR* type) {
    return wcscmp(type, L"s3") == 0 || wcscmp(type, L"b2") == 0;
}

/* What as_of_probe_operation() finds out about a remote, under run_with_password() */
typedef struct {
    const WCHAR* remote;
    const WCHAR* bucket; /* The first component below the remote; NULL: no versioning to read */
    BOOL details;        /* The dialog: the type also when VersionAt decides */
    const WCHAR* stat_subpath; /* Non-NULL: whether this is a folder (lsjson --stat) is wanted too */
    BOOL stat_done, is_dir;
    BOOL need_type;
    RemoteType known;      /* The type of the remote, or of what it is an alias of */
    BOOL alias_versioning; /* Read the versioning of the bucket an alias starts in */
    BOOL versioning_read;
    RcloneResult versioning; /* rclone_bucket_versioning(), once read */
    WCHAR status[RCLONE_WORD_CHARS];
    WCHAR versioning_err[256];
} AsOfProbe;

/*
 * When `known` is a crypt remote (`remote`, or what that alias leads to) storing on S3 or B2, makes
 * it that (RemoteType.crypt), as the remotes' settings tell
 */
static RcloneResult resolve_crypt(const ConfigCall* call, const WCHAR* remote, RemoteType* known, WCHAR* err,
                                  size_t err_cap) {
    RcloneRemoteInfo* list = NULL;
    size_t count           = 0;
    RcloneResult res = rclone_describe_remotes(call->cfg->rclone_path, call->access, call->exec, &list, &count, err,
                                               err_cap);
    if (res != RCLONE_OK) return res;
    RcloneStorage* storage = (RcloneStorage*)malloc(sizeof(RcloneStorage));
    if (storage && rclone_storage_of(list, count, known->alias ? known->name : remote, storage) &&
        type_keeps_versions(storage->type)) {
        known->crypt = TRUE;
        wcscpy_s(known->type, _countof(known->type), storage->type);
        wcscpy_s(known->store, _countof(known->store), storage->name);
        wcscpy_s(known->bucket, _countof(known->bucket), storage->bucket);
    }
    free(storage);
    free(list);
    return RCLONE_OK;
}

static RcloneResult as_of_probe_operation(const ConfigCall* call, void* ctx_ptr) {
    AsOfProbe* pr = (AsOfProbe*)ctx_ptr;
    if (pr->need_type) {
        memset(&pr->known, 0, sizeof(pr->known));
        RcloneResult res = rclone_remote_type(call->cfg->rclone_path, call->access, call->exec, pr->remote,
                                              pr->known.type, call->err, call->err_cap);
        if (res != RCLONE_OK) return res;
        BOOL resolved = TRUE;
        if (wcscmp(pr->known.type, L"alias") == 0) {
            RemoteType behind;
            memset(&behind, 0, sizeof(behind));
            behind.alias = TRUE;
            WCHAR why[256];
            res = rclone_alias_target(call->cfg->rclone_path, call->access, call->exec, pr->remote, behind.name,
                                      behind.type, behind.bucket, why, _countof(why));
            if (res == RCLONE_ERR_PASSWORD_NEEDED || res == RCLONE_ERR_WRONG_PASSWORD || res == RCLONE_ERR_CANCELLED) {
                return res;
            }
            resolved = res == RCLONE_OK;
            if (resolved) {
                pr->known = behind;
            } else { /* Stays an alias of something unknown, asked again next time */
                log_write(L"What the alias %ls leads to is not known: %ls", pr->remote, why);
            }
        }
        if (resolved && wcscmp(pr->known.type, L"crypt") == 0) {
            WCHAR why[256];
            res = resolve_crypt(call, pr->remote, &pr->known, why, _countof(why));
            if (res == RCLONE_ERR_PASSWORD_NEEDED || res == RCLONE_ERR_WRONG_PASSWORD || res == RCLONE_ERR_CANCELLED) {
                return res;
            }
            resolved = res == RCLONE_OK; /* Else it stays a crypt remote, asked again next time */
            if (!resolved) log_write(L"What the crypt remote %ls stores on is not known: %ls", pr->remote, why);
        }
        if (resolved) type_cache_put(call->entry->path, pr->remote, &pr->known);
        pr->need_type = FALSE;
    }
    if (pr->stat_subpath && !pr->stat_done) {
        WIN32_FIND_DATAW item = {0};
        WCHAR unused[256];
        RcloneResult res = rclone_stat(call->cfg->rclone_path, call->access, pr->remote, pr->stat_subpath, call->exec,
                                       &item, unused, _countof(unused));
        if (res == RCLONE_ERR_PASSWORD_NEEDED || res == RCLONE_ERR_WRONG_PASSWORD || res == RCLONE_ERR_CANCELLED) {
            return res;
        }
        pr->is_dir    = res == RCLONE_OK && (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        pr->stat_done = TRUE;
    }
    const WCHAR* asked  = pr->remote;
    const WCHAR* bucket = pr->known.bucket[0] != L'\0' ? NULL : pr->bucket; /* NULL: the one the alias starts in */
    if (pr->known.crypt) { /* crypt has no such command: of the remote it stores on, when its bucket is known */
        asked  = pr->known.store;
        bucket = pr->alias_versioning && asked[0] != L'\0' && pr->known.bucket[0] != L'\0' ? pr->known.bucket : NULL;
    }
    if ((bucket || (pr->alias_versioning && !pr->known.crypt && pr->known.bucket[0] != L'\0')) &&
        !pr->versioning_read && wcscmp(pr->known.type, L"s3") == 0) {
        pr->versioning = rclone_bucket_versioning(call->cfg->rclone_path, call->access, call->exec, asked, bucket,
                                                  pr->status, pr->versioning_err,
                                                  _countof(pr->versioning_err));
        /* Not being able to read it is only a note in the dialog; a password problem is the run's */
        if (pr->versioning == RCLONE_ERR_PASSWORD_NEEDED || pr->versioning == RCLONE_ERR_WRONG_PASSWORD ||
            pr->versioning == RCLONE_ERR_CANCELLED) {
            return pr->versioning;
        }
        pr->versioning_read = TRUE;
    }
    return RCLONE_OK;
}

/*
 * Whether `remote` may be shown as of a time: [Config: <alias>] VersionAt names it, or without
 * VersionAt its type, or that of the remote an alias leads to or crypt stores on, is s3 or b2 (from the cache or
 * rclone; `probe` gets the type). A failure
 * to read the type is returned; *offered tells the answer.
 */
static RcloneResult as_of_offered(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* remote,
                                  const WCHAR* version_at, const RcloneExecOptions* exec, AsOfProbe* probe,
                                  BOOL* offered, WCHAR* err, size_t err_cap) {
    *offered = FALSE;
    err[0]   = L'\0';
    if (!entry->version_at_auto) {
        *offered = config_remote_matches(entry->version_at, remote);
        if (!probe->details) return RCLONE_OK;
    }
    probe->remote    = remote;
    probe->need_type = !type_cache_get(entry->path, remote, &probe->known);
    if (probe->need_type || probe->bucket || probe->stat_subpath || probe->alias_versioning) {
        RcloneResult res =
            run_with_password(cfg, entry, remote, version_at, exec, as_of_probe_operation, probe, err, err_cap);
        if (res != RCLONE_OK) return res;
    }
    if (entry->version_at_auto) *offered = type_keeps_versions(probe->known.type);
    return RCLONE_OK;
}

/*
 * Whether the versions of files on `remote` are listed (the folder "<file>\", and "<remote>
 * [deleted]"): it is offered as of a time, and of type s3 or b2, also behind an alias or
 * crypt (RemoteType). *offered tells, `type` (RCLONE_WORD_CHARS, may be NULL) gets the type; a
 * failure to read it is returned.
 */
static RcloneResult versions_offered(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* remote,
                                     const RcloneExecOptions* exec, BOOL* offered, WCHAR* type, WCHAR* err,
                                     size_t err_cap) {
    AsOfProbe probe;
    memset(&probe, 0, sizeof(probe));
    probe.details    = TRUE; /* The type also when VersionAt names the remote */
    BOOL as_of       = FALSE;
    RcloneResult res = as_of_offered(cfg, entry, remote, NULL, exec, &probe, &as_of, err, err_cap);
    *offered         = res == RCLONE_OK && as_of && type_keeps_versions(probe.known.type);
    if (type) wcscpy_s(type, RCLONE_WORD_CHARS, probe.known.type);
    return res;
}

/* Why `remote` is not offered as of a time, for the user */
static void as_of_refusal(const RcloneConfigEntry* entry, const WCHAR* remote, const WCHAR* type, WCHAR* out,
                          size_t cap);

/*
 * For a path as of a time (typed, or kept in the history after VersionAt changed): RCLONE_OK when
 * the remote is offered so, else RCLONE_ERR_PATH_NOT_FOUND after telling the user why
 */
static RcloneResult check_as_of(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WfxParsedPath* where,
                                const RcloneExecOptions* exec, WCHAR* err, size_t err_cap) {
    if (where->deleted || where->history) {
        BOOL offered     = FALSE;
        RcloneResult res = versions_offered(cfg, entry, where->remote, exec, &offered, NULL, err, err_cap);
        if (res != RCLONE_OK || offered) return res;
        _snwprintf_s(err, err_cap, _TRUNCATE,
                     L"%ls files are listed only on S3 and B2 remotes offered as of a time (VersionAt); "
                     L"'%ls' is not one.", where->deleted ? L"Deleted" : L"Earlier versions of", where->remote);
        report_plugin_error(entry->alias, err);
        return RCLONE_ERR_PATH_NOT_FOUND;
    }
    if (where->version_at[0] == L'\0') return RCLONE_OK;
    AsOfProbe probe;
    memset(&probe, 0, sizeof(probe));
    BOOL offered     = FALSE;
    RcloneResult res = as_of_offered(cfg, entry, where->remote, NULL, exec, &probe, &offered, err, err_cap);
    if (res != RCLONE_OK || offered) return res;
    as_of_refusal(entry, where->remote, probe.known.type, err, err_cap);
    report_plugin_error(entry->alias, err);
    return RCLONE_ERR_PATH_NOT_FOUND;
}

static void as_of_refusal(const RcloneConfigEntry* entry, const WCHAR* remote, const WCHAR* type, WCHAR* out,
                          size_t cap) {
    if (!entry->version_at_auto) {
        _snwprintf_s(out, cap, _TRUNCATE,
                     L"Remote '%ls' is not shown as of an earlier time: VersionAt in [Config: %ls] does not name it.",
                     remote, entry->alias);
    } else {
        _snwprintf_s(out, cap, _TRUNCATE,
                     L"rclone shows earlier versions only of S3 and B2 remotes; '%ls' is of type '%ls'. For a remote "
                     L"that stores on them (combine, union...), name it in VersionAt in [Config: %ls].",
                     remote, type[0] != L'\0' ? type : L"unknown", entry->alias);
    }
}

/*
 * Going to the folder chosen in the dialog. Total Commander ignores FS_EXEC_SYMLINK from
 * "properties", but changes a panel's folder on WM_COPYDATA with dwData "CD" ('C' + 256 * 'D'),
 * the interface tools and scripts drive it with (described by its author on the Total Commander
 * forum, not in the plugin SDK): "<path>\r<other path>\0<flags>\0", either path may be empty, a
 * path in UTF-8 after a byte-order mark, flag S: the first path is for the source (active) panel.
 * Taken over from TCResticBrowser, which goes to the folder of a file's versions the same way.
 *
 * When FsExecuteFileW runs on the thread of Total Commander's window, the message is sent from a
 * timer once that thread is back in its message loop, so that Total Commander has finished Alt+Enter
 * first; one going to a folder at a time is enough for one user.
 */
#define TC_COPYDATA_CD ('C' + 256 * 'D')

/* "\\\<root name>\<alias>\<remote> [<label>]<path of up to 1023 units>\" and its NUL */
#define AS_OF_FOLDER_CHARS (3 * MAX_PATH + 1024 + 32)

static struct {
    HWND total_cmd;
    UINT_PTR timer;
    char data[AS_OF_FOLDER_CHARS * 3 + 16];
    DWORD len;
} g_GoTo;

/*
 * Kills a pending timer (DllMain, on unloading). A thread timer can only be killed by its own
 * thread, the one of Total Commander's window, which is also the one unloading plugins.
 */
static void cancel_go_to(void) {
    if (g_GoTo.timer && KillTimer(NULL, g_GoTo.timer)) g_GoTo.timer = 0;
}

static void send_go_to(void) {
    COPYDATASTRUCT cds = {TC_COPYDATA_CD, g_GoTo.len, g_GoTo.data};
    DWORD_PTR unused   = 0;
    if (!SendMessageTimeoutW(g_GoTo.total_cmd, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG, 5000, &unused)) {
        log_write(L"Total Commander was not asked to go to the folder (error %lu)", GetLastError());
    }
}

static VOID CALLBACK go_to_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD time) {
    (void)hwnd;
    (void)msg;
    (void)time;
    KillTimer(NULL, id);
    if (id == g_GoTo.timer) {
        g_GoTo.timer = 0;
        send_go_to();
    }
}

/* Asks Total Commander (`total_cmd`) to show `folder` in its active panel; FALSE when it cannot be asked */
static BOOL go_to_folder(HWND total_cmd, const WCHAR* folder) {
    static const char bom[] = "\xEF\xBB\xBF";
    for (const WCHAR* p = folder; *p != L'\0'; ++p) { /* "\r" ends the path in "CD": a remote name must not */
        if (*p < 0x20) return FALSE;
    }
    int bytes = WideCharToMultiByte(CP_UTF8, 0, folder, -1, g_GoTo.data + 3, (int)sizeof(g_GoTo.data) - 3 - 4, NULL,
                                    NULL);
    if (!total_cmd || bytes <= 1) return FALSE;
    memcpy(g_GoTo.data, bom, 3);
    char* end = g_GoTo.data + 3 + bytes - 1; /* At the path's NUL */
    memcpy(end, "\r\0S", 4);                 /* No other path; then the flags and their NUL */
    g_GoTo.len       = (DWORD)(end + 4 - g_GoTo.data);
    g_GoTo.total_cmd = total_cmd;
    if (g_GoTo.timer) KillTimer(NULL, g_GoTo.timer);
    g_GoTo.timer = 0;
    if (GetWindowThreadProcessId(total_cmd, NULL) == GetCurrentThreadId()) {
        g_GoTo.timer = SetTimer(NULL, 0, USER_TIMER_MINIMUM, go_to_timer);
        if (g_GoTo.timer) return TRUE;
    }
    send_go_to();
    return TRUE;
}

/*
 * Opens the clipboard for `owner`, trying for up to half a second: clipboard history, managers and
 * remote desktops hold it for moments after each change
 */
static BOOL open_clipboard(HWND owner) {
    for (int i = 0; i < 25; ++i) {
        if (OpenClipboard(owner)) return TRUE;
        Sleep(20);
    }
    return FALSE;
}

static BOOL copy_to_clipboard(HWND owner, const WCHAR* text) {
    size_t bytes = (wcslen(text) + 1) * sizeof(WCHAR);
    HGLOBAL mem  = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void* data   = mem ? GlobalLock(mem) : NULL;
    if (!data) {
        if (mem) GlobalFree(mem);
        return FALSE;
    }
    memcpy(data, text, bytes);
    GlobalUnlock(mem);
    if (!open_clipboard(owner)) {
        GlobalFree(mem);
        return FALSE;
    }
    BOOL ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, mem) != NULL; /* Then owned by the system */
    CloseClipboard();
    if (!ok) GlobalFree(mem);
    return ok;
}

/* What show_as_of_dialog() returns after "File versions" or "Deleted files" copied the path (no Total Commander window) */
#define AS_OF_VERSIONS_COPIED 2001
#define AS_OF_DELETED_COPIED  2002

/* The worker's message to the dialog: a Size or Space run ended */
#define WM_PROPS_JOB_DONE (WM_APP + 1)

/* Upper bound of the details text, in UTF-16 units: rclone's details and what Size and Space add */
#define PROPS_DETAILS_CHARS (RCLONE_DETAILS_BYTES + 4096)

/* A configuration file, a remote with a path of up to 1023 units, and the options */
#define PROPS_COMMAND_CHARS (CONFIG_MAX_PATH + MAX_PATH + 1024 + 256)

/*
 * A Size (`rclone size`) or Space (`rclone about`) run, on a worker thread so that the dialog stays
 * responsive and its button stops it. The worker never asks for a password: the dialog's own runs
 * just proved or cached it, and Total Commander's dialogs belong to its own thread.
 */
typedef struct {
    const PluginConfig* cfg;
    const RcloneConfigEntry* entry;
    const WCHAR* remote;
    const WCHAR* subpath;    /* Size: the folder below the remote */
    const WCHAR* version_at; /* Size: as of this time ("" now) */
    const WCHAR* shown;      /* Size: the remote as its folder is named ("<remote>[ [<label>]]") */
    BOOL space;              /* rclone about, else rclone size */
    HWND dlg;                /* Told when done (WM_PROPS_JOB_DONE) */
    volatile LONG stop;      /* Set by the dialog: the run stops within ~100 ms */
    RcloneResult res;
    WCHAR err[512];
    RcloneSize size;
    ListingAbout about;
    double seconds;
} PropsJob;

typedef struct {
    WCHAR title[MAX_PATH + 16];
    WCHAR what[MAX_PATH * 2 + 64];
    WCHAR note[640];
    WCHAR initial[AS_OF_LABEL_CHARS];
    WCHAR prefix[3 * MAX_PATH + 8]; /* "\\\<root>\<alias>\<remote>" */
    WCHAR rest[1024];               /* The folder below the remote: "" or "\a\b" */
    WCHAR folder[AS_OF_FOLDER_CHARS]; /* What the dialog shows; "" while the time is not one */
    WCHAR versions[AS_OF_FOLDER_CHARS]; /* The file's versions, or the folder's ("<remote> [versions]"); "": none offered */
    WCHAR deleted[AS_OF_FOLDER_CHARS];  /* The folder's deleted files ("<remote> [deleted]"); "": none offered */
    HWND total_cmd;                   /* Total Commander's main window, NULL when unknown: no "Go to folder" */
    BOOL as_of;                       /* The remote is offered as of a time; else `note` says why not */
    BOOL size_offered;                /* Size counts the folder `job.subpath` */
    WCHAR details[PROPS_DETAILS_CHARS];
    WCHAR command[PROPS_COMMAND_CHARS]; /* The rclone command line listing the path; "": none offered */
    PropsJob job;
    HANDLE worker; /* The thread of a Size or Space run, NULL when none was started */
    BOOL running;
    int running_id; /* IDC_PROPS_SIZE or IDC_PROPS_SPACE while running */
} AsOfDialog;

/* The folder for the time typed in the dialog; an invalid time empties it and disables the buttons */
static void as_of_update(HWND dlg, AsOfDialog* d) {
    if (!d->as_of) {
        d->folder[0] = L'\0';
        SetDlgItemTextW(dlg, IDC_AS_OF_PATH, L"");
        EnableWindow(GetDlgItem(dlg, IDC_AS_OF_GO), FALSE);
        EnableWindow(GetDlgItem(dlg, IDC_AS_OF_COPY), FALSE);
        return;
    }
    WCHAR text[64] = {0};
    GetDlgItemTextW(dlg, IDC_AS_OF_TIME, text, _countof(text));
    size_t len       = wcslen(text);
    BOOL blank       = wcsspn(text, L" ") == len;
    ULONGLONG ticks  = 0;
    int offset       = 0;
    BOOL ok          = blank || parse_label(text, len, FALSE, &ticks, &offset);
    if (blank) {
        _snwprintf_s(d->folder, _countof(d->folder), _TRUNCATE, L"%ls%ls\\", d->prefix, d->rest);
    } else if (ok) {
        WCHAR label[AS_OF_LABEL_CHARS];
        format_label(ticks, offset, TIMESTAMP_LABEL_FOLDER, label, _countof(label));
        ok = label[0] != L'\0';
        _snwprintf_s(d->folder, _countof(d->folder), _TRUNCATE, L"%ls [%ls]%ls\\", d->prefix, label, d->rest);
    }
    if (!ok) d->folder[0] = L'\0';
    SetDlgItemTextW(dlg, IDC_AS_OF_PATH,
                    ok ? d->folder
                       : L"Not a date and time: write it as 2026-12-01, 2026-12-01 14:30, 2026-12-01 14:30:05.250 "
                         L"or with a zone: 2026-12-01 14:30 +01:00 (also Z).");
    EnableWindow(GetDlgItem(dlg, IDC_AS_OF_GO), ok && d->total_cmd != NULL);
    EnableWindow(GetDlgItem(dlg, IDC_AS_OF_COPY), ok);
}

static BOOL props_job_stopped(void* user_data) {
    return InterlockedCompareExchange(&((PropsJob*)user_data)->stop, 0, 0) != 0;
}

static RcloneResult props_job_operation(const ConfigCall* call, void* ctx) {
    PropsJob* job = (PropsJob*)ctx;
    if (job->space) {
        return rclone_about(call->cfg->rclone_path, call->access, job->remote, call->exec, &job->about, call->err,
                            call->err_cap);
    }
    return rclone_size(call->cfg->rclone_path, call->access, job->remote, job->subpath, call->exec, &job->size,
                       call->err, call->err_cap);
}

static DWORD WINAPI props_job_thread(LPVOID param) {
    PropsJob* job = (PropsJob*)param;
    t_BackgroundThread = TRUE;
    RcloneExecOptions exec;
    memset(&exec, 0, sizeof(exec));
    exec.timeout_ms  = WFX_RCLONE_TIMEOUT_MS;
    exec.cancel_proc = props_job_stopped;
    exec.cancel_ctx  = job;
    ULONGLONG started = GetTickCount64();
    job->res = run_with_password_ex(job->cfg, job->entry, job->remote, job->space ? NULL : job->version_at, &exec,
                                    props_job_operation, job, FALSE, job->err, _countof(job->err));
    job->seconds = (double)(GetTickCount64() - started) / 1000.0;
    PostMessageW(job->dlg, WM_PROPS_JOB_DONE, 0, 0);
    return 0;
}

/* Appends `text` to the details field and shows it */
static void details_append(HWND dlg, const WCHAR* text) {
    HWND edit = GetDlgItem(dlg, IDC_PROPS_DETAILS);
    int len   = GetWindowTextLengthW(edit);
    SendMessageW(edit, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)text);
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
}

/* `bytes` as listing_format_bytes() writes it, in UTF-16 */
static void format_bytes_w(ULONGLONG bytes, WCHAR* out, size_t cap) {
    char text[64];
    size_t n = listing_format_bytes(bytes, text, sizeof(text));
    if (n >= cap) n = 0;
    for (size_t i = 0; i < n; ++i) out[i] = (WCHAR)text[i];
    out[n] = L'\0';
}

/* What a Size or Space run found, for the details field */
static void props_job_result(const PropsJob* job, WCHAR* out, size_t cap) {
    size_t len = 0;
#define PUT(...)                                                                                                       \
    do {                                                                                                               \
        int n_ = _snwprintf_s(out + len, cap - len, _TRUNCATE, __VA_ARGS__);                                          \
        if (n_ < 0) return;                                                                                            \
        len += (size_t)n_;                                                                                             \
    } while (0)
    out[0] = L'\0';
    if (job->space) {
        PUT(L"\r\nSpace of %ls:", job->remote);
    } else {
        PUT(L"\r\nSize of %ls:%ls:", job->shown, job->subpath);
    }
    if (job->res == RCLONE_ERR_CANCELLED) {
        PUT(L" stopped after %.1f s.\r\n", job->seconds);
        return;
    }
    if (job->res != RCLONE_OK) {
        PUT(L" failed: %ls\r\n",
            job->res == RCLONE_ERR_PASSWORD_NEEDED || job->res == RCLONE_ERR_WRONG_PASSWORD
                ? L"the configuration's password was forgotten meanwhile; list a folder again to enter it."
            : job->res == RCLONE_ERR_TIMEOUT   ? L"rclone did not finish in time."
            : job->res == RCLONE_ERR_JSON_PARSE ? L"rclone printed something the plugin does not understand."
            : job->err[0] != L'\0'              ? job->err
                                                : L"rclone failed.");
        return;
    }
    WCHAR bytes[64];
    if (job->space) {
        static const WCHAR* const names[] = {L"Total", L"Used", L"Free", L"In the trash", L"Other"};
        const uint64_t values[]           = {job->about.total, job->about.used, job->about.free, job->about.trashed,
                                             job->about.other};
        BOOL any = FALSE;
        for (size_t i = 0; i < _countof(values); ++i) {
            if (values[i] == LISTING_SIZE_UNKNOWN) continue;
            format_bytes_w(values[i], bytes, _countof(bytes));
            PUT(L"\r\n  %ls: %ls", names[i], bytes);
            any = TRUE;
        }
        if (job->about.objects != LISTING_SIZE_UNKNOWN) {
            PUT(L"\r\n  Objects: %llu", (unsigned long long)job->about.objects);
            any = TRUE;
        }
        PUT(L"%ls\r\n", any ? L"" : L" the remote tells nothing.");
    } else {
        format_bytes_w(job->size.bytes, bytes, _countof(bytes));
        PUT(L"\r\n  %llu files, %ls", (unsigned long long)job->size.count, bytes);
        if (job->size.sizeless > 0) {
            PUT(L"\r\n  %llu of them of unknown size, not counted", (unsigned long long)job->size.sizeless);
        }
        PUT(L"\r\n  (counted in %.1f s)\r\n", job->seconds);
    }
#undef PUT
}

/* Starts Size or Space (`id`), or stops the one running; the other button waits meanwhile */
static void props_job_toggle(HWND dlg, AsOfDialog* d, int id) {
    if (d->running) {
        if (id == d->running_id) InterlockedExchange(&d->job.stop, 1);
        return;
    }
    if (d->worker) { /* The last one has ended (WM_PROPS_JOB_DONE) */
        WaitForSingleObject(d->worker, INFINITE);
        CloseHandle(d->worker);
        d->worker = NULL;
    }
    d->job.space = id == IDC_PROPS_SPACE;
    d->job.dlg   = dlg;
    d->job.stop  = 0;
    d->job.err[0] = L'\0';
    d->worker    = CreateThread(NULL, 0, props_job_thread, &d->job, 0, NULL);
    if (!d->worker) {
        details_append(dlg, L"\r\nrclone could not be run: no thread.\r\n");
        return;
    }
    d->running    = TRUE;
    d->running_id = id;
    SetDlgItemTextW(dlg, id, L"&Stop");
    EnableWindow(GetDlgItem(dlg, id == IDC_PROPS_SIZE ? IDC_PROPS_SPACE : IDC_PROPS_SIZE), FALSE);
    details_append(dlg, d->job.space ? L"\r\nReading the remote's space (rclone about)..." :
                                       L"\r\nCounting the files below the folder (rclone size)...");
}

static void props_job_done(HWND dlg, AsOfDialog* d) {
    if (!d->running) return;
    WCHAR text[1024];
    props_job_result(&d->job, text, _countof(text));
    details_append(dlg, text);
    log_write(L"Properties: %ls of %ls:%ls %ls in %.1f s", d->job.space ? L"space" : L"size", d->job.remote,
              d->job.space ? L"" : d->job.subpath, d->job.res == RCLONE_OK ? L"read" : L"not read", d->job.seconds);
    d->running = FALSE;
    SetDlgItemTextW(dlg, IDC_PROPS_SIZE, L"&Size");
    SetDlgItemTextW(dlg, IDC_PROPS_SPACE, L"S&pace");
    EnableWindow(GetDlgItem(dlg, IDC_PROPS_SIZE), d->size_offered);
    EnableWindow(GetDlgItem(dlg, IDC_PROPS_SPACE), TRUE);
}

/* Ends the dialog with `result`, stopping a run first (show_as_of waits for its thread) */
static void props_end(HWND dlg, AsOfDialog* d, INT_PTR result) {
    if (d->running) InterlockedExchange(&d->job.stop, 1);
    EndDialog(dlg, result);
}

/* "File versions" and "Deleted files": go to `folder`, or copy it without Total Commander's window */
static void props_go_or_copy(HWND dlg, AsOfDialog* d, const WCHAR* folder, int id, INT_PTR copied) {
    if (folder[0] == L'\0') return;
    if (d->total_cmd) {
        props_end(dlg, d, id);
    } else if (copy_to_clipboard(dlg, folder)) {
        props_end(dlg, d, copied);
    } else {
        log_write(L"The clipboard could not be set");
        MessageBeep(MB_ICONWARNING);
    }
}

/*
 * IDD_AS_OF, the properties of a folder or file: its details on top, read before the dialog
 * opened; "Size" counts the files below a folder and "Space" reads the remote's space, each on a
 * worker thread that the same button (then "Stop") stops. "File versions" (on a remote that
 * lists versions) goes to the folder of the file's versions, or to the folder's files that have
 * earlier ones, and "Deleted files" to the folder's
 * deleted files, or copy their path without Total Commander's window.
 *
 * Below, the remote as of a time, where it is offered: the time typed (it has the focus, selected)
 * names the folder below; "Go to folder" (the default, also Enter) closes and has Total Commander
 * go there, "Copy path" copies the path and closes, Close (also Esc) closes. Without Total
 * Commander's window "Go to folder" is disabled and "Copy path" the default. Where it is not
 * offered, or the bucket keeps no versions, the note says why and Close is the default.
 *
 * At the bottom the rclone command listing the path (props_command); "Copy command" copies it and
 * closes.
 */
static INT_PTR CALLBACK as_of_proc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        AsOfDialog* d = (AsOfDialog*)lparam;
        SetWindowLongPtrW(dlg, DWLP_USER, lparam);
        SetWindowTextW(dlg, d->title);
        SendDlgItemMessageW(dlg, IDC_PROPS_DETAILS, EM_SETLIMITTEXT, PROPS_DETAILS_CHARS * 2, 0);
        SetDlgItemTextW(dlg, IDC_PROPS_DETAILS, d->details);
        SetDlgItemTextW(dlg, IDC_PROPS_COMMAND,
                        d->command[0] != L'\0' ? d->command
                                               : L"Not shown: the path has a character that a command line would not "
                                                 L"take literally (\", %, $, ` or an invisible one).");
        EnableWindow(GetDlgItem(dlg, IDC_PROPS_COPY_COMMAND), d->command[0] != L'\0');
        SetDlgItemTextW(dlg, IDC_AS_OF_WHAT, d->what);
        SetDlgItemTextW(dlg, IDC_AS_OF_NOTE, d->note);
        SetDlgItemTextW(dlg, IDC_AS_OF_TIME, d->initial); /* EN_CHANGE: as_of_update() */
        as_of_update(dlg, d);
        EnableWindow(GetDlgItem(dlg, IDC_AS_OF_TIME), d->as_of);
        EnableWindow(GetDlgItem(dlg, IDC_AS_OF_VERSIONS), d->versions[0] != L'\0');
        EnableWindow(GetDlgItem(dlg, IDC_PROPS_DELETED), d->deleted[0] != L'\0');
        EnableWindow(GetDlgItem(dlg, IDC_PROPS_SIZE), d->size_offered);
        HWND focus = GetDlgItem(dlg, IDC_AS_OF_TIME);
        if (!d->as_of) {
            SendDlgItemMessageW(dlg, IDC_AS_OF_GO, BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
            SendMessageW(dlg, DM_SETDEFID, IDCANCEL, 0);
            focus = GetDlgItem(dlg, IDCANCEL);
        } else if (!d->total_cmd) {
            SendDlgItemMessageW(dlg, IDC_AS_OF_GO, BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
            SendMessageW(dlg, DM_SETDEFID, IDC_AS_OF_COPY, 0);
        }
        SetFocus(focus);
        if (d->as_of) SendMessageW(focus, EM_SETSEL, 0, -1);
        return FALSE; /* Focus set here */
    }
    AsOfDialog* d = (AsOfDialog*)GetWindowLongPtrW(dlg, DWLP_USER);
    if (msg == WM_PROPS_JOB_DONE && d) {
        props_job_done(dlg, d);
        return TRUE;
    }
    if (msg == WM_COMMAND && d) {
        WORD id = LOWORD(wparam);
        if (id == IDC_AS_OF_TIME && HIWORD(wparam) == EN_CHANGE) {
            as_of_update(dlg, d);
            return TRUE;
        }
        if (id == IDCANCEL) {
            props_end(dlg, d, id);
            return TRUE;
        }
        if (id == IDC_PROPS_SIZE || id == IDC_PROPS_SPACE) {
            if (id == IDC_PROPS_SPACE || d->size_offered) props_job_toggle(dlg, d, id);
            return TRUE;
        }
        if (id == IDC_AS_OF_VERSIONS) {
            props_go_or_copy(dlg, d, d->versions, id, AS_OF_VERSIONS_COPIED);
            return TRUE;
        }
        if (id == IDC_PROPS_DELETED) {
            props_go_or_copy(dlg, d, d->deleted, id, AS_OF_DELETED_COPIED);
            return TRUE;
        }
        if (id == IDC_PROPS_COPY_COMMAND) {
            if (d->command[0] == L'\0') return TRUE;
            if (copy_to_clipboard(dlg, d->command)) {
                props_end(dlg, d, id);
            } else {
                log_write(L"The clipboard could not be set");
                MessageBeep(MB_ICONWARNING);
            }
            return TRUE;
        }
        if (id == IDOK && !d->as_of) {
            props_end(dlg, d, IDCANCEL);
            return TRUE;
        }
        if ((id == IDOK || id == IDC_AS_OF_GO || id == IDC_AS_OF_COPY) && d->folder[0] == L'\0') {
            MessageBeep(MB_ICONWARNING); /* Enter while the time is not one */
            return TRUE;
        }
        if (id == IDOK) id = d->total_cmd ? IDC_AS_OF_GO : IDC_AS_OF_COPY;
        if (id == IDC_AS_OF_GO && d->total_cmd) {
            props_end(dlg, d, id);
            return TRUE;
        }
        if (id == IDC_AS_OF_COPY) {
            if (copy_to_clipboard(dlg, d->folder)) {
                props_end(dlg, d, id);
            } else {
                log_write(L"The clipboard could not be set");
                MessageBeep(MB_ICONWARNING);
            }
            return TRUE;
        }
    }
    return FALSE;
}

typedef HANDLE(WINAPI* PFN_SetThreadDpiAwarenessContext)(HANDLE); /* DPI_AWARENESS_CONTEXT, Windows 10 1607+ */

/*
 * Shows IDD_AS_OF per-monitor DPI aware (v2) where Windows offers it (10 1703 and later), so that
 * it is not drawn for the primary monitor and stretched, blurred, on another; the thread's own
 * awareness is restored after (as TCResticBrowser's dialog)
 */
static INT_PTR show_as_of_dialog(HWND owner, AsOfDialog* dialog) {
    HMODULE user = GetModuleHandleW(L"user32.dll");
    PFN_SetThreadDpiAwarenessContext set_dpi =
        user ? (PFN_SetThreadDpiAwarenessContext)(void*)GetProcAddress(user, "SetThreadDpiAwarenessContext") : NULL;
    HANDLE previous = set_dpi ? set_dpi((HANDLE)(INT_PTR)-4) : NULL; /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    INT_PTR shown = DialogBoxParamW(g_Module, MAKEINTRESOURCEW(IDD_AS_OF), owner, as_of_proc, (LPARAM)dialog);
    DWORD error   = GetLastError();
    if (previous) set_dpi(previous);
    SetLastError(error);
    return shown;
}

/* What the dialog says about the remote keeping earlier versions */
static void as_of_note(const AsOfProbe* pr, const WCHAR* bucket, WCHAR* out, size_t cap) {
    if (pr->known.crypt && wcscmp(pr->known.type, L"s3") == 0 && pr->known.bucket[0] == L'\0') {
        wcsncpy_s(out, cap, L"Stored encrypted on S3. The plugin does not know in which bucket, so it cannot tell "
                            L"whether that keeps earlier versions.", _TRUNCATE);
    } else if (wcscmp(pr->known.type, L"s3") == 0 && bucket) {
        if (!pr->versioning_read || pr->versioning != RCLONE_OK) {
            _snwprintf_s(out, cap, _TRUNCATE, L"Whether bucket '%ls' keeps earlier versions could not be read%ls%ls",
                         bucket, pr->versioning_err[0] != L'\0' ? L": " : L".", pr->versioning_err);
        } else if (_wcsicmp(pr->status, L"Enabled") == 0) {
            _snwprintf_s(out, cap, _TRUNCATE, L"Bucket '%ls' keeps earlier versions (versioning enabled).", bucket);
        } else if (_wcsicmp(pr->status, L"Suspended") == 0) {
            _snwprintf_s(out, cap, _TRUNCATE,
                         L"Bucket '%ls' kept earlier versions until its versioning was suspended: changes since then "
                         L"replaced them.", bucket);
        } else {
            _snwprintf_s(out, cap, _TRUNCATE,
                         L"Bucket '%ls' keeps no earlier versions (versioning %ls): there is no earlier time, and no "
                         L"deleted file, to show.", bucket, pr->status);
        }
    } else if (wcscmp(pr->known.type, L"s3") == 0) {
        wcsncpy_s(out, cap, L"Applies to every bucket of the remote; Alt+Enter in a bucket tells whether it keeps "
                            L"earlier versions.", _TRUNCATE);
    } else if (wcscmp(pr->known.type, L"b2") == 0) {
        wcsncpy_s(out, cap, L"B2 keeps earlier versions as long as the bucket's lifecycle rules say.", _TRUNCATE);
    } else {
        _snwprintf_s(out, cap, _TRUNCATE,
                     L"Remote of type '%ls': it shows earlier versions only where it stores on S3 or B2 with versioning; "
                     L"the plugin cannot check that.", pr->known.type[0] != L'\0' ? pr->known.type : L"unknown");
    }
}

/* TRUE for the remote types that store hashes: elsewhere (local, sftp...) rclone may read whole files */
static BOOL type_stores_hashes(const WCHAR* type) {
    static const WCHAR* const types[] = {L"s3",    L"b2",       L"azureblob", L"swift", L"drive",
                                         L"onedrive", L"dropbox", L"box",       L"pcloud"};
    for (size_t i = 0; i < _countof(types); ++i) {
        if (wcscmp(type, types[i]) == 0) return TRUE;
    }
    return FALSE;
}

/*
 * Whether `where`, named like a version of the file its folder is named after but not listed
 * lately, is a file by itself: one stored in a folder beside that file ("a.txt/latest a.txt", as
 * after a copied folder of versions was uploaded)
 */
typedef struct {
    const WfxParsedPath* where;
    BOOL found;
} RealFileContext;

static RcloneResult real_file_operation(const ConfigCall* call, void* ctx_ptr) {
    RealFileContext* ctx  = (RealFileContext*)ctx_ptr;
    WIN32_FIND_DATAW item = {0};
    RcloneResult res = rclone_stat(call->cfg->rclone_path, call->access, ctx->where->remote, ctx->where->subpath,
                                   call->exec, &item, call->err, call->err_cap);
    ctx->found       = res == RCLONE_OK && (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    if (res == RCLONE_ERR_PASSWORD_NEEDED || res == RCLONE_ERR_WRONG_PASSWORD || res == RCLONE_ERR_CANCELLED) return res;
    return RCLONE_OK; /* Not there: a version, or what the copy itself reports */
}

/* What details_operation() reads: `rclone lsjson --stat --metadata` of one path */
typedef struct {
    const WCHAR* remote;
    const WCHAR* subpath;
    BOOL hashes;
    char text[RCLONE_DETAILS_BYTES];
} DetailsRead;

static RcloneResult details_operation(const ConfigCall* call, void* ctx_ptr) {
    DetailsRead* ctx = (DetailsRead*)ctx_ptr;
    return rclone_stat_details(call->cfg->rclone_path, call->access, ctx->remote, ctx->subpath, ctx->hashes,
                               call->exec, ctx->text, sizeof(ctx->text), call->err, call->err_cap);
}

/* What service_operation() reads: which service a remote uses (rclone_remote_service) */
typedef struct {
    const WCHAR* remote;
    const WCHAR* type;
    WCHAR value[RCLONE_SERVICE_CHARS];
} ServiceRead;

static RcloneResult service_operation(const ConfigCall* call, void* ctx_ptr) {
    ServiceRead* ctx = (ServiceRead*)ctx_ptr;
    return rclone_remote_service(call->cfg->rclone_path, call->access, call->exec, ctx->remote, ctx->type, ctx->value,
                                 call->err, call->err_cap);
}

/* Appends to `out` (`cap` units) formatted text, its line breaks made CRLF for an edit field */
static void details_add(WCHAR* out, size_t cap, const WCHAR* format, ...) {
    WCHAR text[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(text, _countof(text), _TRUNCATE, format, args);
    va_end(args);
    size_t len = wcslen(out);
    for (const WCHAR* p = text; *p && len + 2 < cap; ++p) {
        if (*p == L'\n') out[len++] = L'\r';
        out[len++] = *p;
    }
    out[len] = L'\0';
}

/* Appends the line about a remote itself: its type, what an alias leads to or crypt stores on, the service used */
static void describe_remote(const PluginConfig* cfg, const RcloneConfigEntry* entry, const WCHAR* remote,
                            const RemoteType* known, const RcloneExecOptions* exec, WCHAR* out, size_t cap) {
    const WCHAR* type = known->crypt ? L"crypt" : known->type[0] != L'\0' ? known->type : L"unknown";
    details_add(out, cap, L"Remote %ls, ", remote);
    if (known->alias && known->name[0] != L'\0') {
        details_add(out, cap, L"an alias of %ls, of type %ls", known->name, type);
    } else {
        details_add(out, cap, known->alias ? L"an alias of a remote of type %ls" : L"of type %ls", type);
    }
    if (known->crypt && known->store[0] != L'\0') {
        details_add(out, cap, L", stored on %ls, of type %ls", known->store, known->type);
    } else if (known->crypt) {
        details_add(out, cap, L", stored on a remote of type %ls", known->type);
    }
    ServiceRead service = {known->crypt ? known->store : known->alias ? known->name : remote, known->type, {0}};
    const WCHAR* label  = service.remote[0] != L'\0' ? rclone_service_label(known->type) : NULL;
    WCHAR unused[256];
    if (label && run_with_password(cfg, entry, remote, NULL, exec, service_operation, &service, unused,
                                   _countof(unused)) == RCLONE_OK && service.value[0] != L'\0') {
        details_add(out, cap, L", %ls %ls", label, service.value);
    }
    details_add(out, cap, L"\n");
}

/* Appends UTF-8 lines (rclone_stat_details) to `out`, CRLF */
static void details_add_utf8(WCHAR* out, size_t cap, const char* text) {
    int chars = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    WCHAR* wide = chars > 0 ? (WCHAR*)malloc((size_t)chars * sizeof(WCHAR)) : NULL;
    if (!wide) return;
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, chars);
    size_t len = wcslen(out);
    for (const WCHAR* p = wide; *p && len + 2 < cap; ++p) {
        if (*p == L'\n') out[len++] = L'\r';
        out[len++] = *p;
    }
    out[len] = L'\0';
    free(wide);
}

/* listing_shell_safe() of UTF-16 text */
static BOOL shell_safe(const WCHAR* text) {
    int bytes  = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    char* utf8 = bytes > 0 ? (char*)malloc((size_t)bytes) : NULL;
    if (!utf8) return FALSE;
    BOOL ok = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, utf8, bytes, NULL, NULL) == bytes &&
              listing_shell_safe(utf8);
    free(utf8);
    return ok;
}

/*
 * The configuration file rclone uses for `entry`: the one given, else rclone's own - rclone.conf
 * next to rclone.exe, before %APPDATA%\rclone\rclone.conf. The older places rclone looks at last are
 * left out: `out` then names a file that does not exist. "" when the file given is not there.
 *
 * TRUE when `rclone` typed by the user finds the same file by itself: it is the one in %APPDATA%,
 * none lies next to rclone.exe (the user's `rclone` may be another one), and RCLONE_CONFIG, which
 * the plugin does not pass on, is not set.
 * Worked out here rather than asked of `rclone config paths`, which creates the folder in %APPDATA%
 * when there is no configuration at all.
 */
static DECLSPEC_NOINLINE BOOL config_file_used(const PluginConfig* cfg, const RcloneConfigEntry* entry, WCHAR* out,
                                               size_t cap) {
    if (entry->path[0] == L'\0' && entry->settings_error[0] != L'\0') { /* Its file was not found: not rclone's own */
        out[0] = L'\0';
        return FALSE;
    }
    WCHAR usual[MAX_PATH + 32] = {0}, beside[CONFIG_MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"APPDATA", usual, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wcscat_s(usual, _countof(usual), L"\\rclone\\rclone.conf");
    } else {
        usual[0] = L'\0';
    }
    const WCHAR* sep = wcsrchr(cfg->rclone_path, L'\\');
    if (sep) {
        _snwprintf_s(beside, _countof(beside), _TRUNCATE, L"%.*ls\\rclone.conf", (int)(sep - cfg->rclone_path),
                     cfg->rclone_path);
    }
    BOOL has_beside   = beside[0] != L'\0' && GetFileAttributesW(beside) != INVALID_FILE_ATTRIBUTES;
    BOOL redirected   = GetEnvironmentVariableW(L"RCLONE_CONFIG", NULL, 0) > 1;
    const WCHAR* used = entry->path[0] != L'\0' ? entry->path : has_beside ? beside : usual;
    wcsncpy_s(out, cap, used, _TRUNCATE);
    return _wcsicmp(used, usual) == 0 && !has_beside && !redirected;
}

/* The configuration file the user has to tell `rclone` (--config) to read what the plugin reads; "": none */
static void config_to_name(const PluginConfig* cfg, const RcloneConfigEntry* entry, WCHAR* out, size_t cap) {
    BOOL implied = config_file_used(cfg, entry, out, cap);
    /* rclone's own file in one of the places it looks at last */
    if (entry->path[0] == L'\0' && GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) implied = TRUE;
    if (implied) out[0] = L'\0';
}

/*
 * The command line that lists `path` (`path_len` units, below `remote` of type `type`) in a
 * terminal: `rclone [--config "<file>"] lsl "<remote>:<path>"` and what shows it as the panel does:
 * the time it is shown as of (`version_at`), else, for a folder of a remote that lists versions,
 * the option listing them (rclone lists none for the path of a single file), and last
 * `--max-depth 1` for a folder. "" when a part of it
 * would mean something else to a shell (listing_shell_safe), or is too long.
 */
static DECLSPEC_NOINLINE void props_command(const PluginConfig* cfg, const RcloneConfigEntry* entry,
                                            const WCHAR* remote, const WCHAR* type, const WCHAR* path, size_t path_len,
                                            BOOL folder, const WCHAR* version_at, WCHAR* out, size_t cap) {
    BOOL s3 = wcscmp(type, L"s3") == 0, b2 = wcscmp(type, L"b2") == 0;
    size_t len = 0;
    out[0]     = L'\0';
    WCHAR* config = (WCHAR*)calloc(CONFIG_MAX_PATH, sizeof(WCHAR));
    WCHAR* target = (WCHAR*)calloc(path_len + 1, sizeof(WCHAR));
    if (!config || !target) goto done;
    config_to_name(cfg, entry, config, CONFIG_MAX_PATH);
    for (size_t i = 0; i < path_len; ++i) target[i] = path[i] == L'\\' ? L'/' : path[i];
    if (!shell_safe(config) || !shell_safe(remote) || !shell_safe(target)) goto done;
#define PUT(...)                                                                                                       \
    do {                                                                                                               \
        int n_ = _snwprintf_s(out + len, cap - len, _TRUNCATE, __VA_ARGS__);                                          \
        if (n_ < 0) {                                                                                                  \
            out[0] = L'\0';                                                                                            \
            goto done;                                                                                                 \
        }                                                                                                              \
        len += (size_t)n_;                                                                                             \
    } while (0)
    PUT(L"rclone ");
    if (config[0] != L'\0') PUT(L"--config \"%ls\" ", config);
    PUT(L"lsl \"%ls:%ls\"", remote, target);
    if (version_at[0] != L'\0') {
        if (!b2) PUT(L" --s3-version-at %ls", version_at); /* Another type (combine...) stores on either */
        if (!s3) PUT(L" --b2-version-at %ls", version_at);
    } else if (folder && (s3 || b2)) {
        PUT(L"%ls", s3 ? L" --s3-versions" : L" --b2-versions");
    }
    if (wcscmp(type, L"drive") == 0) { /* The settings that decide what is there at all */
        if (entry->drive_shared_with_me) PUT(L" --drive-shared-with-me");
        if (entry->drive_trashed_only) PUT(L" --drive-trashed-only");
    }
    if (folder) PUT(L" --max-depth 1"); /* As the panel, not everything below; last, where it is easy to change */
#undef PUT
done:
    free(config);
    free(target);
}

/* The label of `ticks` in local time with its zone, to the millisecond */
static void local_label(ULONGLONG ticks, WCHAR* out, size_t cap) {
    format_label(ticks, local_offset_at(ticks), TIMESTAMP_LABEL_TYPED | TIMESTAMP_LABEL_MS, out, cap);
}

/*
 * Alt+Enter on a folder or file inside a remote ("properties"): the dialog of its details and of
 * the remote as of an earlier time, then the folder "<remote> [<time>]" with the same path (a
 * file's folder for a file), or the remote as it is now. On a file of a remote that lists
 * versions, also the folder of its versions, and the folder's deleted files; on a version there,
 * the file's folder as of the version's time. Returns an FS_EXEC_* code.
 *
 * The details of a file are read with `rclone lsjson --stat --metadata` (with hashes where the
 * remote stores them) as the path stands: as of its time, a version as of the version's; those of
 * a deletion marker and of a deleted file come from their listing.
 */
/* Not inlined into FsExecuteFileW, whose other branches have large frames of their own */
static DECLSPEC_NOINLINE int show_as_of(HWND main_win, const WCHAR* remote_name, const WfxParsedPath* where) {
    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* entry = config_find(&cfg, where->alias);
    ConfigCheck check = entry ? check_config(&cfg, entry, remote_name) : CONFIG_CANCELLED;
    if (check != CONFIG_USABLE) {
        config_free(&cfg);
        return check == CONFIG_UNUSABLE ? FS_EXEC_ERROR : FS_EXEC_OK;
    }
    AsOfDialog* d   = (AsOfDialog*)calloc(1, sizeof(AsOfDialog));
    AsOfProbe* pr   = (AsOfProbe*)calloc(1, sizeof(AsOfProbe));
    DetailsRead* dr = (DetailsRead*)calloc(1, sizeof(DetailsRead));
    if (!d || !pr || !dr) {
        free(d);
        free(pr);
        free(dr);
        config_free(&cfg);
        return FS_EXEC_ERROR;
    }

    /*
     * The folder: the path itself, or a file's folder (for a version, the folder of its file).
     * Whether it is a folder comes from the listing Total Commander just showed, else from rclone
     * (as_of_probe_operation). The bucket is the first component either way: what an S3 remote
     * holds at its root are buckets (an alias may start in one: RemoteType.bucket).
     */
    const WCHAR* sub = where->subpath;
    while (*sub == L'\\') sub++;
    if (wcslen(sub) + 2 > _countof(d->rest)) { /* "\\" + the path + NUL; never the remote's root instead */
        log_write(L"Properties of %ls refused: the path is too long", remote_name);
        free(d);
        free(pr);
        free(dr);
        config_free(&cfg);
        return FS_EXEC_ERROR;
    }
    size_t rest_len = wcslen(sub);
    while (rest_len > 0 && sub[rest_len - 1] == L'\\') rest_len--;
    size_t path_len = rest_len; /* The whole path below the remote */
    VersionName version;
    version_name_of(remote_name, entry->path, &version);
    RcloneExecOptions exec;
    memset(&exec, 0, sizeof(exec));
    WfxCancelContext cancel_ctx = {remote_name, entry->alias};
    exec.timeout_ms             = WFX_RCLONE_TIMEOUT_MS;
    exec.cancel_proc            = wfx_cancel_callback;
    exec.cancel_ctx             = &cancel_ctx;
    if (version.candidate && !version.listed && !where->history) { /* As FsGetFileW */
        RealFileContext real = {where, FALSE};
        WCHAR unused[256];
        run_with_password(&cfg, entry, where->remote, where->version_at, &exec, real_file_operation, &real, unused,
                          _countof(unused));
        if (real.found) version.candidate = FALSE;
    }
    BOOL is_version = rest_len > 0 && version.candidate && (!version.listed || version.in_versions);
    BOOL folder     = rest_len == 0;
    BOOL known      = folder || is_version;
    if (!known && version.listed) {
        known  = TRUE;
        folder = (version.item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                 !(where->history && version.item.dwReserved1 == HISTORY_FILE_MARK);
    }
    /* A file of "<remote> [deleted]" as listed: its latest earlier version's time in ftCreationTime */
    BOOL deleted_file = where->deleted && !is_version && version.listed && !version.in_versions && !folder;
    if (is_version) { /* Up from the version and from its file */
        for (int up = 0; up < 2; ++up) {
            while (rest_len > 0 && sub[rest_len - 1] != L'\\') rest_len--;
            while (rest_len > 0 && sub[rest_len - 1] == L'\\') rest_len--;
        }
    }
    WCHAR bucket[MAX_PATH] = {0};
    size_t bucket_len      = wcscspn(sub, L"\\");
    if (rest_len > 0 && bucket_len < MAX_PATH) wmemcpy(bucket, sub, bucket_len);

    pr->bucket                  = bucket[0] != L'\0' ? bucket : NULL;
    pr->details                 = TRUE;
    pr->alias_versioning        = TRUE;
    pr->stat_subpath            = known ? NULL : where->subpath;
    BOOL offered                = FALSE;
    WCHAR err_msg[512];
    RcloneResult res = as_of_offered(&cfg, entry, where->remote, where->version_at, &exec, pr, &offered, err_msg,
                                     _countof(err_msg));
    if (!known && pr->stat_done) folder = pr->is_dir;
    BOOL is_file = !folder && !is_version;
    if (is_file) {
        while (rest_len > 0 && sub[rest_len - 1] != L'\\') rest_len--; /* A file, or not known: its folder */
        while (rest_len > 0 && sub[rest_len - 1] == L'\\') rest_len--;
    }
    if (rest_len + 2 > _countof(d->rest)) rest_len = 0; /* Refused above */
    if (rest_len > 0) {
        d->rest[0] = L'\\';
        wmemcpy(d->rest + 1, sub, rest_len);
        d->rest[rest_len + 1] = L'\0';
    }
    /* Not in a bucket that never had versioning: there is nothing to list (suspended, it may have older ones) */
    BOOL unversioned     = pr->versioning_read && pr->versioning == RCLONE_OK && _wcsicmp(pr->status, L"Unversioned") == 0;
    BOOL versions_listed = offered && type_keeps_versions(pr->known.type) && !unversioned;
    int rc = FS_EXEC_OK;
    if (res != RCLONE_OK) {
        log_write(L"Properties of %ls: %ls", remote_name, err_msg);
        if (res != RCLONE_ERR_CANCELLED) handle_rclone_failure(res, entry->alias, err_msg);
        rc = res == RCLONE_ERR_CANCELLED ? FS_EXEC_OK : FS_EXEC_ERROR;
    } else {
        /* The details */
        WCHAR label[AS_OF_LABEL_CHARS];
        size_t cap = _countof(d->details);
        if (folder) {
            if (path_len == 0) {
                describe_remote(&cfg, entry, where->remote, &pr->known, &exec, d->details, cap);
            } else {
                details_add(d->details, cap, L"Folder %ls:%.*ls\n", where->remote, (int)path_len, sub);
            }
            if (where->deleted) details_add(d->details, cap, L"Listed: the files deleted from it\n");
            if (where->history) details_add(d->details, cap, L"Listed: the files with earlier versions\n");
            details_add(d->details, cap, L"Size counts the files below it, Space reads the remote's.\n");
        } else if (is_version && version.marker) {
            local_label(version.ticks, label, _countof(label));
            details_add(d->details, cap,
                        L"Deletion marker: the file was deleted at %ls.\nIt holds no data; the version before it is "
                        L"the file as it was last.\n", label);
        } else if (deleted_file) {
            ULONGLONG stored  = filetime_ticks(&version.item.ftCreationTime);
            ULONGLONG deleted = filetime_ticks(&version.item.ftLastWriteTime);
            WCHAR bytes[64];
            format_bytes_w(((ULONGLONG)version.item.nFileSizeHigh << 32) | version.item.nFileSizeLow, bytes,
                           _countof(bytes));
            details_add(d->details, cap, L"Deleted file %ls:%.*ls\n", where->remote, (int)path_len, sub);
            if (deleted > stored) {
                local_label(deleted, label, _countof(label));
                details_add(d->details, cap, L"Deleted: %ls\n", label);
            } else {
                details_add(d->details, cap, L"Deleted: after its last version (no deletion marker listed: %ls)\n",
                            wcscmp(pr->known.type, L"b2") == 0 ? L"B2 hides files without one" : L"none left");
            }
            local_label(stored, label, _countof(label));
            details_add(d->details, cap, L"Last version: stored %ls, %ls\nCopying it (F5) copies that version.\n",
                        label, bytes);
        } else if (is_file || is_version) {
            WCHAR* file_subpath = NULL;
            const WCHAR* unused = NULL;
            WCHAR at[RCLONE_VERSION_AT_CHARS] = {0};
            const WCHAR* version_at = where->version_at;
            if (is_version) {
                file_subpath = split_last(where->subpath, &unused);
                if (version.ticks != 0) format_version_at(version.ticks, at, _countof(at));
                version_at = at;
                if (version.ticks != 0) {
                    local_label(version.ticks, label, _countof(label));
                    details_add(d->details, cap, L"Version stored at %ls\n", label);
                } else {
                    details_add(d->details, cap, L"The latest version\n");
                }
            } else if (where->version_at[0] != L'\0') {
                local_label(where->as_of_ticks, label, _countof(label));
                details_add(d->details, cap, L"As of %ls\n", label);
            }
            dr->remote  = where->remote;
            dr->subpath = is_version ? file_subpath : where->subpath;
            dr->hashes  = !pr->known.crypt && type_stores_hashes(pr->known.type);
            RcloneResult details = dr->subpath ? run_with_password(&cfg, entry, where->remote, version_at, &exec,
                                                                   details_operation, dr, err_msg, _countof(err_msg))
                                               : RCLONE_ERR_INVALID_ARG;
            if (details == RCLONE_OK) {
                details_add_utf8(d->details, cap, dr->text);
                if (pr->known.crypt) {
                    details_add(d->details, cap, L"(No hashes: a crypt remote has none.)\n");
                } else if (!dr->hashes) {
                    details_add(d->details, cap, L"(No hashes: a remote of type %ls would compute them from the "
                                                 L"whole file.)\n", pr->known.type[0] != L'\0' ? pr->known.type : L"unknown");
                }
            } else if (details == RCLONE_ERR_PATH_NOT_FOUND && where->history) {
                details_add(d->details, cap, L"File %ls:%.*ls\nIt is deleted; File versions lists its versions.\n",
                            where->remote, (int)path_len, sub);
            } else {
                details_add(d->details, cap, L"The details could not be read%ls%ls\n",
                            details == RCLONE_ERR_CANCELLED ? L" (cancelled)" : L": ",
                            details == RCLONE_ERR_CANCELLED ? L"" : err_msg[0] != L'\0' ? err_msg : L"rclone failed.");
            }
            log_write(L"Properties of %ls: details %ls", remote_name, details == RCLONE_OK ? L"read" : L"not read");
            free(file_subpath);
        }

        /* The remote as of a time */
        d->as_of = offered && !unversioned; /* Else only what is there now, less what was added since */
        _snwprintf_s(d->title, _countof(d->title), _TRUNCATE, L"%ls properties", where->remote);
        _snwprintf_s(d->what, _countof(d->what), _TRUNCATE,
                     is_version && version.ticks != 0
                         ? (version.marker ? L"Show %ls:%.*ls as it was just before this deletion, or at:"
                                           : L"Show %ls:%.*ls as it was when this version was stored, or at:")
                     : deleted_file ? L"Show %ls:%.*ls as it was when the last version was stored, or at:"
                                    : L"Show %ls:%.*ls as it was at:",
                     where->remote, (int)rest_len, sub);
        if (offered) {
            as_of_note(pr, pr->known.bucket[0] != L'\0' ? pr->known.bucket : pr->bucket, d->note, _countof(d->note));
        } else {
            as_of_refusal(entry, where->remote, pr->known.type, d->note, _countof(d->note));
        }
        ULONGLONG ticks = 0;
        int offset      = 0;
        if (is_version && version.ticks != 0) {
            ticks  = version.marker ? version.ticks - TIMESTAMP_TICKS_PER_MS : version.ticks;
            offset = local_offset_at(ticks);
        } else if (deleted_file) {
            ticks  = filetime_ticks(&version.item.ftCreationTime);
            offset = local_offset_at(ticks);
        } else if (where->version_at[0] != L'\0') {
            ticks  = where->as_of_ticks;
            offset = where->as_of_offset;
        } else {
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            ticks  = filetime_ticks(&now);
            ticks -= ticks % 10000000ULL; /* Proposed to the second */
            offset = local_offset_at(ticks);
        }
        format_label(ticks, offset, TIMESTAMP_LABEL_TYPED, d->initial, _countof(d->initial));
        _snwprintf_s(d->prefix, _countof(d->prefix), _TRUNCATE, L"\\\\\\%ls\\%ls\\%ls", cfg.root_name, entry->alias,
                     where->remote);
        WIN32_FIND_DATAW beside = {0};
        BOOL beside_folder      = !version.file_path || !version.listed ||
                             (listing_cache_find(version.file_path, entry->path, version.name, TRUE, &beside, NULL) &&
                              (beside.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
        if (is_file && versions_listed && !where->deleted && !where->history && beside_folder) {
            /* "<file>\\" is, or may be, a folder of that name: there only the versions are shown */
            _snwprintf_s(d->versions, _countof(d->versions), _TRUNCATE, L"%ls [%ls]\\%.*ls\\", d->prefix, HISTORY_LABEL,
                         (int)path_len, sub);
        } else if (is_file && versions_listed) {
            _snwprintf_s(d->versions, _countof(d->versions), _TRUNCATE, L"\\\\\\%ls\\%ls\\%ls\\%.*ls\\", cfg.root_name,
                         entry->alias, where->deleted ? where->remote : where->remote_folder, (int)path_len, sub);
        } else if (folder && versions_listed && !where->history) {
            _snwprintf_s(d->versions, _countof(d->versions), _TRUNCATE, L"%ls [%ls]%ls\\", d->prefix, HISTORY_LABEL,
                         d->rest);
        }
        if (versions_listed && !where->deleted) {
            _snwprintf_s(d->deleted, _countof(d->deleted), _TRUNCATE, L"%ls [%ls]%ls\\", d->prefix, DELETED_LABEL,
                         d->rest);
        }

        /* The command line: a version is its file as of the version's time, as F5 copies it */
        WCHAR shown_at[RCLONE_VERSION_AT_CHARS] = {0};
        size_t command_len = path_len;
        if (is_version) {
            while (command_len > 0 && sub[command_len - 1] != L'\\') command_len--;
            while (command_len > 0 && sub[command_len - 1] == L'\\') command_len--;
        }
        if ((is_version && version.ticks != 0) || deleted_file) {
            format_version_at(ticks, shown_at, _countof(shown_at));
        } else {
            wcscpy_s(shown_at, _countof(shown_at), where->version_at);
        }
        props_command(&cfg, entry, where->remote, pr->known.type, sub, command_len, folder, shown_at, d->command,
                      _countof(d->command));

        /* Size and Space */
        d->size_offered   = folder && !where->deleted && !where->history;
        d->job.cfg        = &cfg;
        d->job.entry      = entry;
        d->job.remote     = where->remote;
        d->job.shown      = where->remote_folder;
        d->job.subpath    = d->rest;
        d->job.version_at = where->version_at;

        d->total_cmd  = main_win ? GetAncestor(main_win, GA_ROOT) : NULL;
        INT_PTR shown = show_as_of_dialog(main_win, d);
        if (d->worker) { /* Stopped by closing the dialog: it ends within ~100 ms */
            InterlockedExchange(&d->job.stop, 1);
            WaitForSingleObject(d->worker, INFINITE);
            CloseHandle(d->worker);
        }
        const WCHAR* target = shown == IDC_AS_OF_GO || shown == IDC_AS_OF_COPY ? d->folder
                            : shown == IDC_PROPS_COPY_COMMAND                  ? d->command
                            : shown == IDC_PROPS_DELETED || shown == AS_OF_DELETED_COPIED ? d->deleted
                                                                                          : d->versions;
        if (shown == IDC_AS_OF_GO || shown == IDC_AS_OF_VERSIONS || shown == IDC_PROPS_DELETED) {
            BOOL asked = go_to_folder(d->total_cmd, target);
            log_write(L"Properties of %ls: %ls %ls", remote_name, asked ? L"going to" : L"could not go to", target);
        } else if (shown == IDC_AS_OF_COPY || shown == IDC_PROPS_COPY_COMMAND || shown == AS_OF_VERSIONS_COPIED ||
                   shown == AS_OF_DELETED_COPIED) {
            log_write(L"Properties of %ls: %ls copied to the clipboard", remote_name, target);
        } else if (shown <= 0) {
            log_write(L"Properties of %ls: the dialog could not be shown (error %lu)", remote_name, GetLastError());
        }
    }
    version_name_free(&version);
    free(d);
    free(pr);
    free(dr);
    config_free(&cfg);
    return rc;
}

/* ------------------------------------------------------------------------------------------ */
/* Plugin entry points                                                                        */
/* ------------------------------------------------------------------------------------------ */

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        /* No DisableThreadLibraryCalls: Microsoft advises against it with the static CRT (/MT) */
        g_Module = (HMODULE)hinstDLL;
        config_set_plugin_dir_from_module((HMODULE)hinstDLL);
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
        /*
         * Debug builds only (build.cmd check): the plugin's own static CRT reports an assertion or
         * an invalid parameter to stderr and the debugger, not in a modal dialog that would stop an
         * unattended test run with nobody to click it
         */
        _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
        _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (lpvReserved == NULL) cancel_go_to(); /* Unloaded, not the process ending: no timer into freed code */
        release_password_session(lpvReserved != NULL);
        type_cache_clear();
    }
    return TRUE;
}

/*
 * Total Commander calls this only while installing the plugin (without FsInitW) and stores the
 * answer in wincmd.ini, so a later change of RootName needs the plugin to be added again. The
 * API is ANSI: a configured name the ANSI code page cannot represent, or one longer than maxlen,
 * yields the default name instead of question marks or a truncated name.
 */
void __stdcall FsGetDefRootName(char* DefRootName, int maxlen) {
    if (DefRootName == NULL || maxlen <= 0) return;
    WCHAR name[MAX_PATH];
    load_root_name(name, _countof(name));
    char ansi[MAX_PATH * 4];
    if (!root_name_to_ansi(name, ansi, (int)sizeof(ansi)) || strlen(ansi) >= (size_t)maxlen) {
        WideCharToMultiByte(CP_ACP, 0, CONFIG_DEFAULT_ROOT_NAME, -1, ansi, (int)sizeof(ansi), NULL, NULL);
    }
    strncpy_s(DefRootName, (size_t)maxlen, ansi, _TRUNCATE);
}

int __stdcall FsInit(int PluginNr, tProgressProc pProgressProc, tLogProc pLogProc, tRequestProc pRequestProc) {
    (void)pProgressProc;
    (void)pLogProc;
    (void)pRequestProc;
    g_PluginNr = PluginNr;
    return 0;
}

int __stdcall FsInitW(int PluginNr, tProgressProcW pProgressProcW, tLogProcW pLogProcW, tRequestProcW pRequestProcW) {
    clear_password_session();
    InterlockedExchange(&g_Connected, FALSE); /* A new session of Total Commander knows of no connection */
    g_PluginNr     = PluginNr;
    g_ProgressProc = pProgressProcW;
    g_LogProc      = pLogProcW;
    g_RequestProc  = pRequestProcW;

    PluginConfig cfg; /* Applies [Logging] LogPath before the first log line */
    load_config(&cfg);
    config_free(&cfg);
    log_write(L"FsInitW: TCRcloneBrowser %hs (%u-bit), plugin directory %ls", RCLONE_WFX_PRODUCT_VER,
              (unsigned)(sizeof(void*) * 8), config_get_plugin_dir());
    return 0;
}

/* DefaultIniName tells where Total Commander keeps its settings: the first place for our INI (see config.h) */
void __stdcall FsSetDefaultParams(FsDefaultParamStruct* dps) {
    if (dps) config_set_tc_default_ini(dps->DefaultIniName);
}

/* Logs the effective configuration: files and programs only, the INI holds no secret */
static void log_configuration(const PluginConfig* cfg) {
    if (!log_enabled()) return;
    WCHAR log_path[CONFIG_MAX_PATH];
    log_get_path(log_path, _countof(log_path));
    log_write(L"Configuration: %ls", cfg->ini_path[0] != L'\0' ? cfg->ini_path : L"(none)");
    if (cfg->rclone_path_error[0] != L'\0') {
        log_write(L"  rclone.exe: %ls", cfg->rclone_path_error);
    } else {
        log_write(L"  RclonePath resolved to: %ls", cfg->rclone_path);
    }
    log_write(L"  RootName: %ls; LogPath: %ls", cfg->root_name, log_path);
    log_write(L"  PasswordTimeoutSeconds: %lu; PasswordTimeoutResetOnUse: %ls; ListingCacheSeconds: %lu; "
              L"ConnectionLog: %ls",
              (unsigned long)cfg->password_timeout_s, cfg->password_timeout_reset_on_use ? L"yes" : L"no",
              (unsigned long)cfg->listing_cache_s, cfg->connection_log ? L"yes" : L"no");
    log_write(L"  %u configurations:", (unsigned)cfg->config_count);
    for (size_t i = 0; i < cfg->config_count; ++i) {
        const RcloneConfigEntry* e = &cfg->configs[i];
        log_write(L"    %ls = %ls", e->alias, e->path[0] != L'\0' ? e->path : L"(rclone's default configuration file)");
        if (e->settings_error[0] != L'\0') log_write(L"      unusable: %ls", e->settings_error);
        if (e->password_command[0] != L'\0') log_write(L"      PasswordCommand: %ls", e->password_command);
        if (e->server_modtime[0] != L'\0') log_write(L"      ServerModTime: %ls", e->server_modtime);
        if (e->no_modtime[0] != L'\0') log_write(L"      NoModTime: %ls", e->no_modtime);
        if (e->connect_timeout_s > 0) log_write(L"      ConnectTimeoutSeconds: %lu", (unsigned long)e->connect_timeout_s);
        if (e->low_level_retries >= 0) log_write(L"      LowLevelRetries: %d", e->low_level_retries);
        if (e->drive_skip_gdocs || e->drive_skip_shortcuts || e->drive_shared_with_me || e->drive_trashed_only ||
            e->drive_export_formats[0] != L'\0') {
            log_write(L"      Drive:%ls%ls%ls%ls%ls%ls", e->drive_skip_gdocs ? L" SkipGdocs" : L"",
                      e->drive_skip_shortcuts ? L" SkipShortcuts" : L"", e->drive_shared_with_me ? L" SharedWithMe" : L"",
                      e->drive_trashed_only ? L" TrashedOnly" : L"",
                      e->drive_export_formats[0] != L'\0' ? L" ExportFormats=" : L"", e->drive_export_formats);
        }
    }
}

/* Reentrant directory enumeration state returned as HANDLE by FsFindFirstW */
typedef struct {
    WIN32_FIND_DATAW* items;
    size_t count;
    size_t current_index;
} WfxFindHandle;

/* Wraps a heap-allocated WIN32_FIND_DATAW array into a WfxFindHandle */
static HANDLE wrap_find_items(WIN32_FIND_DATAW* items, size_t count, WIN32_FIND_DATAW* first_out) {
    if (count == 0) {
        free(items);
        SetLastError(ERROR_NO_MORE_FILES);
        return INVALID_HANDLE_VALUE;
    }
    WfxFindHandle* handle = (WfxFindHandle*)calloc(1, sizeof(WfxFindHandle));
    if (!handle) {
        free(items);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    handle->items         = items;
    handle->count         = count;
    handle->current_index = 1;
    *first_out            = items[0];
    return (HANDLE)handle;
}

/*
 * "<alias>.rclone-config.url" at the plugin root: an internet shortcut to the alias's configuration
 * file, made when it is listed, copied, viewed or opened. It holds the file's path only, never
 * anything of its content. An internet shortcut rather than a .lnk: it is text, and the TCWebView
 * lister plugin shows what it leads to.
 */
#define CONFIG_LINK_SUFFIX L".rclone-config.url"

/* The configuration whose shortcut `name` is, NULL for none; an alias of that very name comes first */
static const RcloneConfigEntry* config_of_link(const PluginConfig* cfg, const WCHAR* name) {
    size_t len = wcslen(name), suffix = wcslen(CONFIG_LINK_SUFFIX);
    if (len <= suffix || len >= MAX_PATH || _wcsicmp(name + len - suffix, CONFIG_LINK_SUFFIX) != 0 ||
        is_forget_entry_name(name) || config_find(cfg, name)) {
        return NULL;
    }
    WCHAR alias[MAX_PATH];
    wmemcpy(alias, name, len - suffix);
    alias[len - suffix] = L'\0';
    return config_find(cfg, alias);
}

/* Room for a shortcut: "file:///", a path of which each unit may become three bytes as "%XX", twice */
#define CONFIG_LINK_BYTES (CONFIG_MAX_PATH * 3 * 3 + CONFIG_MAX_PATH * 5 + 128)

/*
 * The text of an internet shortcut to the file `path`, into `out` (CONFIG_LINK_BYTES); returns its
 * length, 0 when it cannot be written. [InternetShortcut] has the path percent-encoded as UTF-8;
 * Windows takes such bytes for its ANSI code page, so a path with other than ASCII characters also
 * gets the section Windows itself writes and reads first then, [InternetShortcut.W], in UTF-7.
 */
static size_t config_link_text(const WCHAR* path, char* out) {
    BOOL unc = TRUE; /* file://server/share/... */
    if (_wcsnicmp(path, L"\\\\?\\UNC\\", 8) == 0) {
        path += 8;
    } else if (wcsncmp(path, L"\\\\?\\", 4) == 0) {
        path += 4;
        unc = FALSE;
    } else if (wcsncmp(path, L"\\\\", 2) == 0) {
        path += 2;
    } else {
        unc = FALSE;
    }
    const char* prefix = unc ? "file://" : "file:///";
    size_t path_chars  = wcslen(path);
    WCHAR* wide        = (WCHAR*)calloc(path_chars * 3 + 16, sizeof(WCHAR));
    char* utf8         = (char*)malloc(path_chars * 3 + 1);
    size_t len = 0, w = 0;
    BOOL ascii = TRUE;
    if (path_chars > 0 && path_chars < CONFIG_MAX_PATH && wide && utf8 &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf8, (int)(path_chars * 3 + 1), NULL, NULL) > 0) {
        len = (size_t)snprintf(out, CONFIG_LINK_BYTES, "[InternetShortcut]\r\nURL=%s", prefix);
        for (const unsigned char* p = (const unsigned char*)utf8; *p; ++p) {
            if (*p == '\\') {
                out[len++] = '/';
            } else if (*p <= 0x20 || *p >= 0x7F || strchr("%#?\"<>^`{|}", *p)) {
                len += (size_t)snprintf(out + len, CONFIG_LINK_BYTES - len, "%%%02X", *p);
            } else {
                out[len++] = (char)*p;
            }
        }
        for (const char* p = prefix; *p; ++p) wide[w++] = (WCHAR)*p;
        for (const WCHAR* p = path; *p; ++p) { /* The same, the other characters as they are */
            if (*p >= 0x7F) ascii = FALSE;
            if (*p == L'\\') {
                wide[w++] = L'/';
            } else if (*p <= 0x20 || (*p < 0x7F && strchr("%#?\"<>^`{|}", (char)*p))) {
                w += (size_t)_snwprintf_s(wide + w, 4, _TRUNCATE, L"%%%02X", (unsigned)*p);
            } else {
                wide[w++] = *p;
            }
        }
        if (!ascii) {
            static const char section[] = "\r\n[InternetShortcut.W]\r\nURL=";
            memcpy(out + len, section, sizeof(section) - 1);
            int n = WideCharToMultiByte(CP_UTF7, 0, wide, (int)w, out + len + sizeof(section) - 1,
                                        (int)(CONFIG_LINK_BYTES - len - sizeof(section) - 2), NULL, NULL);
            if (n > 0) len += sizeof(section) - 1 + (size_t)n;
        }
        out[len++] = '\r';
        out[len++] = '\n';
    }
    free(wide);
    free(utf8);
    return len;
}

/* The shortcut of `entry` and its file's time; 0 when the file is not there (else the length, `*text` heap) */
static size_t config_link_make(const PluginConfig* cfg, const RcloneConfigEntry* entry, char** text, FILETIME* time) {
    WCHAR file[CONFIG_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA attr;
    *text = NULL;
    config_file_used(cfg, entry, file, _countof(file));
    if (file[0] == L'\0' || !GetFileAttributesExW(file, GetFileExInfoStandard, &attr)) return 0;
    *time      = attr.ftLastWriteTime;
    *text      = (char*)malloc(CONFIG_LINK_BYTES);
    size_t len = *text ? config_link_text(file, *text) : 0;
    if (len == 0) {
        free(*text);
        *text = NULL;
    }
    return len;
}

/* FsGetFileW for a configuration's shortcut; the local name was checked. Returns an FS_FILE_* code */
static DECLSPEC_NOINLINE int copy_config_link(const WCHAR* name, const WCHAR* local, BOOL overwrite) {
    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* entry = config_of_link(&cfg, name);
    char* text                     = NULL;
    FILETIME time                  = {0};
    size_t len                     = entry ? config_link_make(&cfg, entry, &text, &time) : 0;
    int ret                        = FS_FILE_NOTFOUND;
    if (len > 0) {
        ret = rclone_write_local_file(local, text, len, overwrite, &time) == RCLONE_OK ? FS_FILE_OK : FS_FILE_WRITEERROR;
    }
    free(text);
    config_free(&cfg);
    return ret;
}

/* The root "\": the forget entry (while passwords are cached), then a folder per configuration */
static HANDLE enumerate_root(WIN32_FIND_DATAW* FindData) {
    PluginConfig cfg;
    load_config(&cfg);
    log_configuration(&cfg);
    unsigned cached = cached_password_count();
    WIN32_FIND_DATAW* items = (WIN32_FIND_DATAW*)calloc(cfg.config_count * 2 + 1, sizeof(WIN32_FIND_DATAW));
    if (!items) {
        config_free(&cfg);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    size_t count = 0;
    if (cached > 0) {
        items[count].dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        FS_SET_TIME_UNKNOWN(items[count].ftLastWriteTime);
        _snwprintf_s(items[count].cFileName, MAX_PATH, _TRUNCATE, L"%ls%u Password%ls", FORGET_ENTRY_PREFIX, cached,
                     cached == 1 ? L"" : L"s");
        count++;
    }
    for (size_t i = 0; i < cfg.config_count; ++i) {
        if (is_forget_entry_name(cfg.configs[i].alias)) {
            log_write(L"Alias '%ls' is reserved for the forget command and not listed", cfg.configs[i].alias);
            continue;
        }
        items[count].dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        FS_SET_TIME_UNKNOWN(items[count].ftLastWriteTime);
        wcsncpy_s(items[count].cFileName, MAX_PATH, cfg.configs[i].alias, _TRUNCATE);
        count++;
    }
    for (size_t i = 0; i < cfg.config_count; ++i) { /* A shortcut to each configuration file that is there */
        WIN32_FIND_DATAW* item = &items[count];
        char* text = NULL;
        if (_snwprintf_s(item->cFileName, MAX_PATH, _TRUNCATE, L"%ls%ls", cfg.configs[i].alias, CONFIG_LINK_SUFFIX) < 0 ||
            config_of_link(&cfg, item->cFileName) != &cfg.configs[i]) {
            continue;
        }
        size_t len = config_link_make(&cfg, &cfg.configs[i], &text, &item->ftLastWriteTime); /* The configuration's */
        if (len == 0) continue;
        free(text);
        item->dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        item->nFileSizeLow     = (DWORD)len;
        count++;
    }
    config_free(&cfg);
    return wrap_find_items(items, count, FindData);
}

/* What FsFindFirstW lists below a configuration */
typedef struct {
    const WfxParsedPath* where;
    WIN32_FIND_DATAW* items;
    size_t count;
    BOOL names_file; /* The path turned out to name a file (then RCLONE_ERR_PATH_NOT_FOUND) */
} ListContext;

/*
 * The last component of `subpath` (L"" or "\a\b"), or NULL at the remote's root. `rclone lsjson` of a
 * file lists that file alone, exactly like a folder holding just a file of the same name.
 */
static const WCHAR* last_component(const WCHAR* subpath) {
    size_t len = wcslen(subpath);
    while (len > 0 && subpath[len - 1] == L'\\') len--;
    if (len == 0) return NULL;
    size_t start = len;
    while (start > 0 && subpath[start - 1] != L'\\') start--;
    return subpath + start;
}

/*
 * Adds the made file `name` to `items` (with room for it) unless an entry has that name. Its size is
 * not known before it is made, so it shows as 0; its date is that of the listing.
 */
static void add_made_file(WIN32_FIND_DATAW* items, size_t* count, const WCHAR* name) {
    for (size_t i = 0; i < *count; ++i) {
        if (_wcsicmp(items[i].cFileName, name) == 0) return;
    }
    WIN32_FIND_DATAW* item = &items[(*count)++];
    memset(item, 0, sizeof(*item));
    wcscpy_s(item->cFileName, _countof(item->cFileName), name);
    item->dwFileAttributes = FILE_ATTRIBUTE_READONLY;
    item->dwReserved1      = MADE_FILE_MARK;
    GetSystemTimeAsFileTime(&item->ftLastWriteTime);
}

/* The made file `where` names (its *_CSV_NAME), or NULL; `v` tells whether the remote has an entry of that name */
static const WCHAR* made_file_name(const WfxParsedPath* where, const VersionName* v) {
    if (where->level != WFX_PATH_REMOTE) return NULL;
    const WCHAR* last = last_component(where->subpath);
    if (!last) return _wcsicmp(where->remote_folder, REMOTES_CSV_NAME) == 0 ? REMOTES_CSV_NAME : NULL;
    const WCHAR* name = where->history ? VERSIONS_CSV_NAME : where->deleted ? DELETED_CSV_NAME : NULL;
    if (!name || _wcsicmp(last, name) != 0 || (v->listed && v->item.dwReserved1 != MADE_FILE_MARK)) return NULL;
    return name;
}

/* How long a listing may take longer to tell which of its folders hold nothing */
#define EMPTY_FOLDERS_TIMEOUT_MS 5000

/*
 * Leaves out of a listing of `where` (`items`, `*count` changes) the folders that hold nothing:
 * as of a time, those with only later or then deleted files below them; else those without deleted
 * files, or without earlier versions (`what`). rclone lists them all (rclone_folders_holding). When that is not known
 * within EMPTY_FOLDERS_TIMEOUT_MS, or rclone fails, every folder stays. So do
 * the folders at the root of an S3 or B2 remote, its buckets: reading them all would take too long.
 * Only ESC is returned as a failure.
 */
static RcloneResult drop_empty_folders(const ConfigCall* call, const WfxParsedPath* where, RcloneHolds what,
                                       WIN32_FIND_DATAW* items, size_t* count) {
    size_t folders = 0;
    for (size_t i = 0; i < *count; ++i) {
        if ((items[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) folders++;
    }
    if (folders == 0) return RCLONE_OK;
    if (!last_component(where->subpath)) {
        RemoteType type;
        if (!type_cache_get(call->entry->path, where->remote, &type) ||
            (type_keeps_versions(type.type) && type.bucket[0] == L'\0')) {
            return RCLONE_OK;
        }
    }
    BOOL* holds = (BOOL*)calloc(*count, sizeof(BOOL));
    if (!holds) return RCLONE_OK;
    RcloneExecOptions exec = *call->exec;
    exec.timeout_ms        = EMPTY_FOLDERS_TIMEOUT_MS;
    WCHAR why[256];
    RcloneResult res = rclone_folders_holding(call->cfg->rclone_path, call->access, where->remote, where->subpath,
                                              what, &exec, items, *count, holds, why, _countof(why));
    if (res == RCLONE_OK) {
        size_t kept = 0;
        for (size_t i = 0; i < *count; ++i) {
            if ((items[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || holds[i]) items[kept++] = items[i];
        }
        if (kept < *count) {
            conn_log(FALSE, call->entry->alias, L"%ls:%ls: %u folders left out, %ls in them", where->remote,
                     where->subpath, (unsigned)(*count - kept),
                     what == RCLONE_HOLDS_DELETED   ? L"nothing deleted"
                     : what == RCLONE_HOLDS_EARLIER ? L"no earlier versions"
                                                    : L"nothing was");
        }
        *count = kept;
    } else if (res == RCLONE_ERR_TIMEOUT) {
        conn_log(FALSE, call->entry->alias, L"%ls:%ls: too much below it to tell empty folders in %u s, all are shown",
                 where->remote, where->subpath, EMPTY_FOLDERS_TIMEOUT_MS / 1000u);
    } else if (res != RCLONE_ERR_CANCELLED) {
        log_write(L"Empty folders of %ls:%ls not told: %ls", where->remote, where->subpath, why);
    }
    free(holds);
    return res == RCLONE_ERR_CANCELLED ? res : RCLONE_OK;
}

static RcloneResult list_operation(const ConfigCall* call, void* ctx_ptr) {
    ListContext* ctx = (ListContext*)ctx_ptr;
    ULONGLONG started = GetTickCount64();
    RcloneResult res;
    if (ctx->where->level == WFX_PATH_CONFIG) {
        res = rclone_list_remotes(call->cfg->rclone_path, call->access, call->exec, &ctx->items, &ctx->count, call->err,
                                  call->err_cap);
        if (res == RCLONE_OK) {
            conn_log(FALSE, call->entry->alias, L"%u remotes listed by rclone in %.1f s", (unsigned)ctx->count,
                     (double)(GetTickCount64() - started) / 1000.0);
        }
        if (res == RCLONE_OK && ctx->count > 0) {
            WIN32_FIND_DATAW* more =
                (WIN32_FIND_DATAW*)realloc(ctx->items, (ctx->count + 1) * sizeof(WIN32_FIND_DATAW));
            if (more) {
                size_t with_file = ctx->count;
                ctx->items       = more;
                add_made_file(ctx->items, &with_file, REMOTES_CSV_NAME);
                ctx->count = with_file;
            }
        }
        return res;
    }
    res = rclone_list_folder(call->cfg->rclone_path, call->access, ctx->where->remote, ctx->where->subpath, call->exec,
                             &ctx->items, &ctx->count, call->err, call->err_cap);
    if (res != RCLONE_OK) return res;

    /* A path that names a file is listed by rclone as that file: then it is no folder */
    const WCHAR* last = last_component(ctx->where->subpath);
    if (last && ctx->count == 1 && (ctx->items[0].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
        wcsncmp(ctx->items[0].cFileName, last, wcscspn(last, L"\\")) == 0 &&
        ctx->items[0].cFileName[wcscspn(last, L"\\")] == L'\0') {
        WIN32_FIND_DATAW self = {0};
        res = rclone_stat(call->cfg->rclone_path, call->access, ctx->where->remote, ctx->where->subpath, call->exec,
                          &self, call->err, call->err_cap);
        if (res == RCLONE_OK && (self.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            /* Unless there is a folder of that name too (S3): then it is what was entered */
            free(ctx->items);
            res = rclone_list_folder_beside_file(call->cfg->rclone_path, call->access, ctx->where->remote,
                                                 ctx->where->subpath, call->exec, &ctx->items, &ctx->count, call->err,
                                                 call->err_cap);
            if (res == RCLONE_OK && ctx->count == 0) {
                res             = RCLONE_ERR_PATH_NOT_FOUND;
                ctx->names_file = TRUE;
            }
        }
        if (res != RCLONE_OK) {
            free(ctx->items);
            ctx->items = NULL;
            ctx->count = 0;
            return res;
        }
    }
    if (ctx->where->version_at[0] != L'\0') {
        res = drop_empty_folders(call, ctx->where, RCLONE_HOLDS_ANYTHING, ctx->items, &ctx->count);
        if (res != RCLONE_OK) {
            free(ctx->items);
            ctx->items = NULL;
            ctx->count = 0;
            return res;
        }
    }
    conn_log(FALSE, call->entry->alias, L"%ls:%ls listed by rclone in %.1f s (%u entries)", ctx->where->remote,
             ctx->where->subpath, (double)(GetTickCount64() - started) / 1000.0, (unsigned)ctx->count);
    return RCLONE_OK;
}

/* What versions_operation() lists: the versions of the file `where->subpath` names */
typedef struct {
    const WfxParsedPath* where;
    BOOL with_deleted; /* Its deletion markers too (S3) */
    WIN32_FIND_DATAW* items;
    size_t count;
} VersionsContext;

static RcloneResult versions_operation(const ConfigCall* call, void* ctx_ptr) {
    VersionsContext* ctx = (VersionsContext*)ctx_ptr;
    const WCHAR* file    = NULL;
    WCHAR* folder        = split_last(ctx->where->subpath, &file);
    if (!folder) return RCLONE_ERR_PATH_NOT_FOUND;
    ULONGLONG started   = GetTickCount64();
    RcloneVersion* list = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(call->cfg->rclone_path, call->access, ctx->where->remote, folder, file,
                                            ctx->with_deleted, call->exec, &list, &count, call->err, call->err_cap);
    if (res == RCLONE_OK && count > 0) {
        ctx->items = (WIN32_FIND_DATAW*)calloc(count, sizeof(WIN32_FIND_DATAW));
        if (!ctx->items) res = RCLONE_ERR_OUT_OF_MEMORY;
    }
    for (size_t i = 0; res == RCLONE_OK && i < count; ++i) {
        WCHAR label[AS_OF_LABEL_CHARS];
        if (list[i].ticks != 0) {
            format_label(list[i].ticks, local_offset_at(list[i].ticks), TIMESTAMP_LABEL_FOLDER | TIMESTAMP_LABEL_MS,
                         label, _countof(label));
        } else {
            wcscpy_s(label, _countof(label), VERSION_LATEST);
        }
        WIN32_FIND_DATAW* item = &ctx->items[ctx->count];
        *item                  = list[i].find;
        if (label[0] == L'\0' ||
            _snwprintf_s(item->cFileName, _countof(item->cFileName), _TRUNCATE, L"%ls %ls%ls%ls", label,
                         list[i].deleted ? VERSION_DELETED : L"", list[i].deleted ? L" " : L"", file) < 0) {
            log_write(L"A version of %ls:%ls is left out: its name would be too long", ctx->where->remote,
                      ctx->where->subpath);
            continue;
        }
        ctx->count++;
    }
    free(list);
    free(folder);
    if (res != RCLONE_OK) {
        free(ctx->items);
        ctx->items = NULL;
        ctx->count = 0;
        return res;
    }
    conn_log(FALSE, call->entry->alias, L"%ls:%ls: %u versions listed by rclone in %.1f s", ctx->where->remote,
             ctx->where->subpath, (unsigned)ctx->count, (double)(GetTickCount64() - started) / 1000.0);
    return RCLONE_OK;
}

/*
 * The folder of the versions of the file `where` names, if its remote lists them
 * (versions_offered); else RCLONE_ERR_PATH_NOT_FOUND, as before there were such folders
 */
static RcloneResult list_versions_folder(const PluginConfig* cfg, const RcloneConfigEntry* entry,
                                         const WfxParsedPath* where, const RcloneExecOptions* exec,
                                         WIN32_FIND_DATAW** items, size_t* count, WCHAR* err, size_t err_cap) {
    *items           = NULL;
    *count           = 0;
    BOOL offered     = FALSE;
    WCHAR type[RCLONE_WORD_CHARS] = {0};
    RcloneResult res = versions_offered(cfg, entry, where->remote, exec, &offered, type, err, err_cap);
    if (res != RCLONE_OK) return res;
    if (!offered) {
        _snwprintf_s(err, err_cap, _TRUNCATE, L"%ls:%ls is a file; versions are listed only on S3 and B2 remotes "
                     L"offered as of a time (VersionAt)", where->remote, where->subpath);
        return RCLONE_ERR_PATH_NOT_FOUND;
    }
    VersionsContext ctx = {where, wcscmp(type, L"s3") == 0, NULL, 0};
    res = run_with_password(cfg, entry, where->remote, NULL, exec, versions_operation, &ctx, err, err_cap);
    *items = ctx.items;
    *count = ctx.count;
    return res;
}

static void set_filetime_ticks(FILETIME* ft, ULONGLONG ticks) {
    ft->dwLowDateTime  = (DWORD)(ticks & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(ticks >> 32);
}

/* Orders a folder's versions by name, folders before files of the same name, then by time */
static int compare_folder_versions(const void* a, const void* b) {
    const RcloneVersion* x = (const RcloneVersion*)a;
    const RcloneVersion* y = (const RcloneVersion*)b;
    int c = wcscmp(x->find.cFileName, y->find.cFileName);
    if (c != 0) return c;
    BOOL x_dir = (x->find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    BOOL y_dir = (y->find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (x_dir != y_dir) return x_dir ? -1 : 1;
    return x->ticks < y->ticks ? -1 : x->ticks > y->ticks ? 1 : 0;
}

/* What deleted_operation() lists: the folder `where->subpath` of "<remote> [deleted]" */
typedef struct {
    const WfxParsedPath* where;
    BOOL with_deleted; /* Deletion markers tell when (S3) */
    WIN32_FIND_DATAW* items;
    size_t count;
} DeletedContext;

/*
 * The folders of a folder that hold deleted files (drop_empty_folders), and its files without a
 * latest version: each as its latest earlier version (the size, and that version's time in
 * ftCreationTime: what is copied), dated when it was deleted - the newest deletion marker after
 * that version, else (B2, whose listing has none) the version's time.
 */
static RcloneResult deleted_operation(const ConfigCall* call, void* ctx_ptr) {
    DeletedContext* ctx = (DeletedContext*)ctx_ptr;
    ULONGLONG started   = GetTickCount64();
    RcloneVersion* list = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(call->cfg->rclone_path, call->access, ctx->where->remote,
                                            ctx->where->subpath, NULL, ctx->with_deleted, call->exec, &list, &count,
                                            call->err, call->err_cap);
    if (res == RCLONE_OK && count > 0) {
        ctx->items = (WIN32_FIND_DATAW*)calloc(count + 1, sizeof(WIN32_FIND_DATAW)); /* And the made file */
        if (!ctx->items) res = RCLONE_ERR_OUT_OF_MEMORY;
    }
    if (res == RCLONE_OK && count > 1) qsort(list, count, sizeof(RcloneVersion), compare_folder_versions);
    for (size_t i = 0, end = 0; res == RCLONE_OK && i < count; i = end) {
        BOOL dir = (list[i].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        BOOL latest = FALSE;
        const RcloneVersion* newest = NULL;
        ULONGLONG marker = 0;
        for (end = i; end < count && wcscmp(list[end].find.cFileName, list[i].find.cFileName) == 0 &&
                      ((list[end].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == dir;
             ++end) {
            if (list[end].deleted) {
                marker = list[end].ticks; /* Ordered by time: the newest is last */
            } else if (list[end].ticks == 0) {
                latest = TRUE;
            } else {
                newest = &list[end];
            }
        }
        if (dir) {
            ctx->items[ctx->count++] = list[i].find;
        } else if (!latest && newest) {
            WIN32_FIND_DATAW* item = &ctx->items[ctx->count++];
            *item                  = newest->find;
            set_filetime_ticks(&item->ftCreationTime, newest->ticks);
            set_filetime_ticks(&item->ftLastWriteTime, marker > newest->ticks ? marker : newest->ticks);
        }
    }
    free(list);
    if (res == RCLONE_OK) res = drop_empty_folders(call, ctx->where, RCLONE_HOLDS_DELETED, ctx->items, &ctx->count);
    if (res != RCLONE_OK) {
        free(ctx->items);
        ctx->items = NULL;
        ctx->count = 0;
        return res;
    }
    BOOL files = FALSE;
    for (size_t i = 0; i < ctx->count; ++i) {
        if ((ctx->items[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) files = TRUE;
    }
    conn_log(FALSE, call->entry->alias, L"%ls:%ls: %u deleted files and folders listed by rclone in %.1f s",
             ctx->where->remote, ctx->where->subpath, (unsigned)ctx->count,
             (double)(GetTickCount64() - started) / 1000.0);
    if (files) add_made_file(ctx->items, &ctx->count, DELETED_CSV_NAME);
    return RCLONE_OK;
}

/*
 * The folder `where->subpath` of "<remote> [versions]" (a DeletedContext, `with_deleted` unused):
 * the folders that hold a file with earlier versions, and such files, each as a marked folder
 * (HISTORY_FILE_MARK) dated as its newest version. Of a file and a folder of one name (S3 allows
 * that) only one is shown, as Total Commander could not tell them apart: the file when it is there
 * now with earlier versions, else the folder.
 */
static RcloneResult history_operation(const ConfigCall* call, void* ctx_ptr) {
    DeletedContext* ctx = (DeletedContext*)ctx_ptr;
    ULONGLONG started   = GetTickCount64();
    RcloneVersion* list = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(call->cfg->rclone_path, call->access, ctx->where->remote,
                                            ctx->where->subpath, NULL, FALSE, call->exec, &list, &count, call->err,
                                            call->err_cap);
    if (res == RCLONE_OK && count > 0) {
        ctx->items = (WIN32_FIND_DATAW*)calloc(count + 1, sizeof(WIN32_FIND_DATAW)); /* And the made file */
        if (!ctx->items) res = RCLONE_ERR_OUT_OF_MEMORY;
    }
    if (res == RCLONE_OK && count > 1) qsort(list, count, sizeof(RcloneVersion), compare_folder_versions);
    for (size_t i = 0, end = 0; res == RCLONE_OK && i < count; i = end) {
        BOOL dir      = (list[i].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        BOOL earlier  = FALSE;
        size_t newest = i; /* The latest version sorts first (ticks 0), else the newest is the last */
        for (end = i; end < count && wcscmp(list[end].find.cFileName, list[i].find.cFileName) == 0 &&
                      ((list[end].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == dir;
             ++end) {
            if (list[end].ticks == 0) continue;
            earlier = TRUE;
            if (list[i].ticks != 0) newest = end;
        }
        if (!dir && (!earlier || (ctx->count > 0 && wcscmp(ctx->items[ctx->count - 1].cFileName,
                                                           list[i].find.cFileName) == 0))) {
            continue;
        }
        if (dir && end + 1 < count && list[end].ticks == 0 && list[end + 1].ticks != 0 &&
            wcscmp(list[end].find.cFileName, list[i].find.cFileName) == 0 &&
            wcscmp(list[end + 1].find.cFileName, list[i].find.cFileName) == 0 &&
            (list[end].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            conn_log(FALSE, call->entry->alias, L"%ls:%ls: '%ls' is a file and a folder; its versions are listed, not "
                                                L"those of the files in the folder",
                     ctx->where->remote, ctx->where->subpath, list[i].find.cFileName);
            continue;
        }
        WIN32_FIND_DATAW* item = &ctx->items[ctx->count++];
        *item                  = list[newest].find;
        if (!dir) {
            if (list[newest].ticks != 0) set_filetime_ticks(&item->ftLastWriteTime, list[newest].ticks);
            item->nFileSizeHigh = item->nFileSizeLow = 0;
            item->dwReserved1   = HISTORY_FILE_MARK;
        }
    }
    free(list);
    if (res == RCLONE_OK) res = drop_empty_folders(call, ctx->where, RCLONE_HOLDS_EARLIER, ctx->items, &ctx->count);
    if (res != RCLONE_OK) {
        free(ctx->items);
        ctx->items = NULL;
        ctx->count = 0;
        return res;
    }
    BOOL files = FALSE;
    for (size_t i = 0; i < ctx->count; ++i) { /* Only now folders: they are not among those checked above */
        if (ctx->items[i].dwReserved1 == HISTORY_FILE_MARK) {
            ctx->items[i].dwFileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY;
            files                          = TRUE;
        }
    }
    conn_log(FALSE, call->entry->alias, L"%ls:%ls: %u folders and files with earlier versions listed by rclone in %.1f s",
             ctx->where->remote, ctx->where->subpath, (unsigned)ctx->count,
             (double)(GetTickCount64() - started) / 1000.0);
    if (files) add_made_file(ctx->items, &ctx->count, VERSIONS_CSV_NAME);
    return RCLONE_OK;
}

HANDLE __stdcall FsFindFirst(char* Path, WIN32_FIND_DATAA* FindData) {
    (void)Path;
    if (FindData) memset(FindData, 0, sizeof(WIN32_FIND_DATAA));
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return INVALID_HANDLE_VALUE;
}

HANDLE __stdcall FsFindFirstW(WCHAR* Path, WIN32_FIND_DATAW* FindData) {
    if (!Path || !FindData) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    memset(FindData, 0, sizeof(WIN32_FIND_DATAW));

    WfxParsedPath where;
    if (!parse_wfx_path(Path, &where)) {
        SetLastError(ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    BOOL refresh = note_listed_again(Path);
    if (where.level == WFX_PATH_ROOT) return enumerate_root(FindData);

    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* entry = is_forget_entry_name(where.alias) ? NULL : config_find(&cfg, where.alias);
    if (!entry) {
        log_write(L"List %ls: no configuration '%ls' in %ls", Path, where.alias, cfg.ini_path);
        config_free(&cfg);
        SetLastError(ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    ConfigCheck check = check_config(&cfg, entry, Path);
    if (check != CONFIG_USABLE) {
        config_free(&cfg);
        SetLastError(check == CONFIG_CANCELLED ? ERROR_CANCELLED : ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }

    WfxCancelContext cancel_ctx = {Path, entry->alias};
    RcloneExecOptions exec;
    memset(&exec, 0, sizeof(exec));
    exec.timeout_ms  = WFX_RCLONE_TIMEOUT_MS;
    exec.cancel_proc = wfx_cancel_callback;
    exec.cancel_ctx  = &cancel_ctx;
    WCHAR err_msg[512];
    RcloneResult res = check_as_of(&cfg, entry, &where, &exec, err_msg, _countof(err_msg));
    if (res != RCLONE_OK) {
        log_write(L"List %ls refused: %ls", Path, err_msg);
        if (res != RCLONE_ERR_PATH_NOT_FOUND) handle_rclone_failure(res, entry->alias, err_msg);
        config_free(&cfg);
        SetLastError(res == RCLONE_ERR_CANCELLED ? ERROR_CANCELLED : ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }

    if (where.level == WFX_PATH_REMOTE && !refresh) {
        WIN32_FIND_DATAW* cached = NULL;
        size_t cached_count      = 0;
        ULONGLONG age_ms         = 0;
        if (listing_cache_take(Path, entry->path, &cached, &cached_count, &age_ms)) {
            log_write(L"List %ls: from memory, read %.1f s ago", Path, (double)age_ms / 1000.0);
            conn_log(FALSE, entry->alias, L"%ls:%ls shown from memory, read %.0f s ago (Ctrl+R reads it again)",
                     where.remote, where.subpath, (double)age_ms / 1000.0);
            config_free(&cfg);
            return wrap_find_items(cached, cached_count, FindData);
        }
    }

    /*
     * A file's path, "<file>\" as Total Commander is asked to go there, is the folder of its
     * versions. That it is a file comes from the listing of its folder Total Commander showed, else
     * from rclone listing the path (list_operation).
     */
    BOOL names_file = FALSE, listed = FALSE;
    if (where.level == WFX_PATH_REMOTE && last_component(where.subpath)) {
        const WCHAR* file     = NULL;
        WCHAR* parent         = split_last(Path, &file);
        WIN32_FIND_DATAW item = {0};
        BOOL in_versions      = FALSE;
        listed     = parent && listing_cache_find(parent, entry->path, file, TRUE, &item, &in_versions) && !in_versions;
        names_file = listed && item.dwReserved1 != MADE_FILE_MARK && ((item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                                (where.history && item.dwReserved1 == HISTORY_FILE_MARK));
        free(parent);
    }

    log_write(L"List %ls%ls", Path, refresh ? L" (listed again: refresh)" : L"");
    ULONGLONG generation = listing_cache_generation();
    ListContext ctx      = {&where, NULL, 0, FALSE};
    res                  = RCLONE_OK;
    if (!names_file && where.history) {
        /* Not listed lately: a file if it has versions, else a folder */
        if (!listed && last_component(where.subpath)) {
            res        = list_versions_folder(&cfg, entry, &where, &exec, &ctx.items, &ctx.count, err_msg,
                                              _countof(err_msg));
            names_file = res == RCLONE_OK && ctx.count > 0;
            if (res == RCLONE_ERR_PATH_NOT_FOUND) res = RCLONE_OK;
        }
        if (res == RCLONE_OK && !names_file) {
            free(ctx.items);
            DeletedContext history = {&where, FALSE, NULL, 0};
            res = run_with_password(&cfg, entry, where.remote, NULL, &exec, history_operation, &history, err_msg,
                                    _countof(err_msg));
            ctx.items = history.items;
            ctx.count = history.count;
        }
    } else if (!names_file && where.deleted) {
        RemoteType type;
        memset(&type, 0, sizeof(type));
        type_cache_get(entry->path, where.remote, &type); /* check_as_of() read it */
        DeletedContext deleted = {&where, wcscmp(type.type, L"s3") == 0, NULL, 0};
        res = run_with_password(&cfg, entry, where.remote, NULL, &exec, deleted_operation, &deleted, err_msg,
                                _countof(err_msg));
        ctx.items = deleted.items;
        ctx.count = deleted.count;
    } else if (!names_file) {
        res = run_with_password(&cfg, entry, where.level == WFX_PATH_REMOTE ? where.remote : NULL, where.version_at,
                                &exec, list_operation, &ctx, err_msg, _countof(err_msg));
        names_file = res == RCLONE_ERR_PATH_NOT_FOUND && ctx.names_file;
        if (names_file) {
            res = list_versions_folder(&cfg, entry, &where, &exec, &ctx.items, &ctx.count, err_msg,
                                       _countof(err_msg));
        }
        /* "<file>\" of a file deleted since: the folder of its versions, if it has any */
        if (res == RCLONE_ERR_PATH_NOT_FOUND && !names_file && where.level == WFX_PATH_REMOTE &&
            where.version_at[0] == L'\0' && last_component(where.subpath)) {
            WCHAR versions_err[512];
            WIN32_FIND_DATAW* items = NULL;
            size_t count            = 0;
            if (list_versions_folder(&cfg, entry, &where, &exec, &items, &count, versions_err,
                                     _countof(versions_err)) == RCLONE_OK && count > 0) {
                res        = RCLONE_OK;
                names_file = TRUE;
                ctx.items  = items;
                ctx.count  = count;
            } else {
                free(items);
            }
        }
    } else {
        res = list_versions_folder(&cfg, entry, &where, &exec, &ctx.items, &ctx.count, err_msg, _countof(err_msg));
    }
    if (res != RCLONE_OK) {
        log_write(L"List %ls failed: %ls", Path, err_msg);
        if (res != RCLONE_ERR_CANCELLED && res != RCLONE_ERR_PATH_NOT_FOUND) conn_log(FALSE, entry->alias, L"%ls", err_msg);
        handle_rclone_failure(res, entry->alias, err_msg);
        config_free(&cfg);
        return INVALID_HANDLE_VALUE;
    }
    if (where.level == WFX_PATH_REMOTE) listing_cache_put(Path, entry->path, ctx.items, ctx.count, generation, names_file);
    config_free(&cfg);
    return wrap_find_items(ctx.items, ctx.count, FindData);
}

BOOL __stdcall FsFindNext(HANDLE Hdl, WIN32_FIND_DATAA* FindData) {
    (void)Hdl;
    (void)FindData;
    return FALSE;
}

BOOL __stdcall FsFindNextW(HANDLE Hdl, WIN32_FIND_DATAW* FindData) {
    if (Hdl == INVALID_HANDLE_VALUE || Hdl == NULL || FindData == NULL) return FALSE;
    WfxFindHandle* handle = (WfxFindHandle*)Hdl;
    if (handle->current_index >= handle->count) return FALSE;
    *FindData = handle->items[handle->current_index++];
    return TRUE;
}

int __stdcall FsFindClose(HANDLE Hdl) {
    if (Hdl != INVALID_HANDLE_VALUE && Hdl != NULL) {
        WfxFindHandle* handle = (WfxFindHandle*)Hdl;
        free(handle->items);
        free(handle);
    }
    return 0;
}

/* The configuration's folder "\<alias>": its file and how its password is given */
static int show_config_properties(const WCHAR* alias) {
    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* e = config_find(&cfg, alias);
    if (!e) e = config_of_link(&cfg, alias);
    if (!e || !g_RequestProc) {
        config_free(&cfg);
        return FS_EXEC_OK;
    }
    WCHAR msg[CONFIG_MAX_PATH * 3 + CONFIG_ERROR_CHARS + 256], unused[4] = {0};
    _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"rclone configuration '%ls'\n\nFile: %ls\nPassword: %ls%ls%ls%ls",
                 e->alias, e->path[0] != L'\0' ? e->path : L"rclone's default configuration file",
                 e->password_command[0] != L'\0' ? L"from the command "
                 : session_exists(e->alias)        ? L"entered, remembered"
                                                   : L"asked for when the file is encrypted",
                 e->password_command,
                 e->settings_error[0] != L'\0' ? L"\n\nUnusable: " : L"", e->settings_error);
    g_RequestProc(g_PluginNr, RT_MsgOK, cfg.root_name, msg, unused, _countof(unused));
    config_free(&cfg);
    return FS_EXEC_OK;
}

/* Alt+Enter on a file the plugin makes: what it is; FALSE for any other path */
static BOOL show_made_file(const WCHAR* path, const WfxParsedPath* where) {
    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* entry = config_find(&cfg, where->alias);
    VersionName version;
    memset(&version, 0, sizeof(version));
    if (entry) version_name_of(path, entry->path, &version);
    const WCHAR* name = entry ? made_file_name(where, &version) : NULL;
    version_name_free(&version);
    if (name && g_RequestProc) {
        WCHAR msg[512], unused[4] = {0};
        _snwprintf_s(msg, _countof(msg), _TRUNCATE,
                     L"%ls\n\nNot on the remote: the plugin makes this list, with rclone, whenever the file is copied or "
                     L"viewed. It holds %ls.", name,
                     wcscmp(name, REMOTES_CSV_NAME) == 0    ? L"the remotes of the configuration, their types and providers"
                     : wcscmp(name, DELETED_CSV_NAME) == 0 ? L"the files deleted from this folder"
                                                           : L"every version of the files in this folder that have earlier ones");
        g_RequestProc(g_PluginNr, RT_MsgOK, cfg.root_name, msg, unused, _countof(unused));
    }
    config_free(&cfg);
    return name != NULL;
}

int __stdcall FsExecuteFileW(HWND MainWin, WCHAR* RemoteName, WCHAR* Verb) {
    if (!RemoteName || !Verb) return FS_EXEC_ERROR;
    WfxParsedPath where;
    BOOL parsed    = parse_wfx_path(RemoteName, &where);
    BOOL is_forget = parsed && where.level == WFX_PATH_CONFIG && is_forget_entry_name(where.alias);

    if (_wcsicmp(Verb, L"open") == 0) {
        if (!is_forget) return FS_EXEC_YOURSELF;
        unsigned n = cached_password_count();
        clear_password_session();
        log_write(L"Forget All Passwords: %u cached password(s) wiped", n);
        report_status(L"All remembered passwords and cached listings forgotten; Disconnect closes this toolbar");
        if (g_RequestProc) {
            WCHAR msg[128], title[MAX_PATH], unused[4] = {0};
            if (n == 0) {
                wcscpy_s(msg, _countof(msg), L"No configuration password was remembered.");
            } else {
                _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"Forgot %u remembered configuration password%ls.", n,
                             n == 1 ? L"" : L"s");
            }
            load_root_name(title, _countof(title));
            g_RequestProc(g_PluginNr, RT_MsgOK, title, msg, unused, _countof(unused));
        }
        wcscpy_s(RemoteName, MAX_PATH, L"\\");
        return FS_EXEC_SYMLINK;
    }
    if (_wcsicmp(Verb, L"properties") == 0) {
        if (parsed && where.level == WFX_PATH_REMOTE && !is_forget_entry_name(where.alias)) {
            if (show_made_file(RemoteName, &where)) return FS_EXEC_OK;
            return show_as_of(MainWin, RemoteName, &where);
        }
        return parsed && where.level == WFX_PATH_CONFIG && !is_forget ? show_config_properties(where.alias) : FS_EXEC_OK;
    }
    /*
     * The transfer mode of the connections toolbar (undocumented verb "MODE I", "MODE A", or
     * "MODE X <text-file extensions>" for automatic): Total Commander only tells the plugin, and
     * rclone cat always delivers the bytes unchanged, so every mode is accepted and ignored
     */
    if (_wcsnicmp(Verb, L"mode", 4) == 0 && (Verb[4] == L'\0' || Verb[4] == L' ')) {
        log_write(L"Transfer mode '%ls' ignored: files are always copied byte for byte", Verb);
        return FS_EXEC_OK;
    }
    return FS_EXEC_ERROR;
}

/*
 * The Disconnect button of Total Commander's connections toolbar (the connection announced by
 * connection_announce): forgets every password and the cached listings, as the forget entry does.
 * Total Commander then switches the panel back to where it was before the connection.
 */
BOOL __stdcall FsDisconnectW(WCHAR* DisconnectRoot) {
    if (!InterlockedExchange(&g_Connected, FALSE)) return TRUE; /* Nothing announced: nothing open */
    unsigned n = cached_password_count();
    clear_password_session();
    log_write(L"Disconnect %ls: %u cached password(s) and the cached listings forgotten",
              DisconnectRoot ? DisconnectRoot : L"(null)", n);
    if (g_LogProc) {
        WCHAR details[] = L"All remembered passwords and cached listings forgotten";
        WCHAR text[]    = L"DISCONNECT \\";
        g_LogProc(g_PluginNr, MSGTYPE_DETAILS, details);
        g_LogProc(g_PluginNr, MSGTYPE_DISCONNECT, text);
    }
    return TRUE;
}

BOOL __stdcall FsDisconnect(char* DisconnectRoot) {
    WCHAR root_w[MAX_PATH];
    if (!DisconnectRoot || MultiByteToWideChar(CP_ACP, 0, DisconnectRoot, -1, root_w, MAX_PATH) == 0) return TRUE;
    return FsDisconnectW(root_w);
}

int __stdcall FsExecuteFile(HWND MainWin, char* RemoteName, char* Verb) {
    WCHAR remote_w[MAX_PATH], verb_w[MAX_PATH];
    if (!RemoteName || !Verb || MultiByteToWideChar(CP_ACP, 0, RemoteName, -1, remote_w, MAX_PATH) == 0 ||
        MultiByteToWideChar(CP_ACP, 0, Verb, -1, verb_w, MAX_PATH) == 0) {
        return FS_EXEC_ERROR;
    }
    int rc = FsExecuteFileW(MainWin, remote_w, verb_w);
    if (rc == FS_EXEC_SYMLINK && WideCharToMultiByte(CP_ACP, 0, remote_w, -1, RemoteName, MAX_PATH, NULL, NULL) == 0) {
        return FS_EXEC_ERROR; /* Cannot hand the new path back */
    }
    return rc;
}

/* ------------------------------------------------------------------------------------------ */
/* Copying a file                                                                             */
/* ------------------------------------------------------------------------------------------ */

typedef struct {
    WCHAR* remote_name;
    WCHAR* local_name;
    ULONGLONG total_size;
} WfxCopyProgressContext;

/* Reports byte-level progress to Total Commander during FsGetFileW; returns TRUE on user abort */
static BOOL wfx_copy_progress_callback(ULONGLONG bytes_written, void* user_data) {
    if (!g_ProgressProc) return FALSE;
    const WfxCopyProgressContext* ctx = (const WfxCopyProgressContext*)user_data;
    int pct = 0;
    if (ctx && ctx->total_size > 0) {
        ULONGLONG raw = (bytes_written * 100ULL) / ctx->total_size;
        pct           = (raw >= 99ULL) ? 99 : (int)raw;
    }
    WCHAR* src = (ctx && ctx->remote_name) ? ctx->remote_name : L"";
    WCHAR* dst = (ctx && ctx->local_name) ? ctx->local_name : L"";
    return g_ProgressProc(g_PluginNr, src, dst, pct) != 0;
}

typedef struct {
    const WfxParsedPath* where;
    const WCHAR* remote_name; /* As Total Commander named it */
    const WCHAR* local_name;
    BOOL overwrite;
    WfxCopyProgressContext* progress;
    const VersionName* version; /* What the name may be */
    const WCHAR* file_subpath;  /* For a version: the file's path below the remote */
    BOOL deleted;               /* A file of "<remote> [deleted]": its latest earlier version */
} GetFileContext;

/*
 * The latest earlier version of the deleted file `subpath` (*ticks, and *item for the copy:
 * dated as stored); RCLONE_ERR_PATH_NOT_FOUND when it has none or is not deleted
 */
static RcloneResult latest_earlier_version(const ConfigCall* call, const WCHAR* remote, const WCHAR* subpath,
                                           ULONGLONG* ticks, WIN32_FIND_DATAW* item) {
    const WCHAR* file = NULL;
    WCHAR* folder     = split_last(subpath, &file);
    if (!folder) return RCLONE_ERR_PATH_NOT_FOUND;
    RcloneVersion* list = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(call->cfg->rclone_path, call->access, remote, folder, file, FALSE,
                                            call->exec, &list, &count, call->err, call->err_cap);
    free(folder);
    *ticks = 0;
    for (size_t i = 0; res == RCLONE_OK && i < count; ++i) {
        if (list[i].ticks == 0) { /* Not deleted (any longer) */
            *ticks = 0;
            break;
        }
        if (list[i].ticks > *ticks) {
            *ticks = list[i].ticks;
            *item  = list[i].find;
        }
    }
    free(list);
    if (res == RCLONE_OK && *ticks == 0) {
        _snwprintf_s(call->err, call->err_cap, _TRUNCATE, L"%ls:%ls is no deleted file with an earlier version",
                     remote, subpath);
        res = RCLONE_ERR_PATH_NOT_FOUND;
    }
    return res;
}

/*
 * Copies the file: only once it is known to be one, from the listing Total Commander just showed
 * (listing_cache_find) or else from `rclone lsjson --stat`, as `rclone cat` of a folder would write
 * all its files into the local one.
 *
 * A version from the folder of a file's versions is the file itself as of the version's time
 * (--s3-version-at, the end of its millisecond; the latest: as it is now). It is one when listed
 * in that folder lately, else when its name is a version's and the folder is a file (lsjson --stat
 * as the path stands); the remote lists versions (FsGetFileW checked).
 *
 * A file of "<remote> [deleted]" is its latest earlier version: the time listed with it, else
 * listed again (latest_earlier_version).
 */
static RcloneResult get_file_operation(const ConfigCall* call, void* ctx_ptr) {
    GetFileContext* ctx     = (GetFileContext*)ctx_ptr;
    const VersionName* v    = ctx->version;
    WIN32_FIND_DATAW item   = {0}; /* Filled by one of two calls: MSVC's C4701 cannot tell */
    BOOL known              = FALSE;
    BOOL is_version         = v->candidate && v->listed && v->in_versions;
    const WCHAR* subpath    = ctx->where->subpath;
    RcloneAccess access     = *call->access;
    RcloneOptions options   = *call->access->options;
    if (v->candidate && !v->listed) {
        WIN32_FIND_DATAW file = {0};
        RcloneResult res = rclone_stat(call->cfg->rclone_path, call->access, ctx->where->remote, ctx->file_subpath,
                                       call->exec, &file, call->err, call->err_cap);
        if (res == RCLONE_ERR_PASSWORD_NEEDED || res == RCLONE_ERR_WRONG_PASSWORD || res == RCLONE_ERR_CANCELLED) {
            return res;
        }
        is_version = res == RCLONE_OK && (file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
        call->err[0] = L'\0';
    }
    if (is_version) {
        options.version_at[0] = L'\0';
        if (v->ticks != 0 && !format_version_at(v->ticks, options.version_at, _countof(options.version_at))) {
            return RCLONE_ERR_INVALID_ARG;
        }
        access.options = &options;
        subpath        = ctx->file_subpath;
        if (v->listed) {
            item  = v->item;
            known = TRUE;
        }
    } else if (ctx->deleted) {
        ULONGLONG ticks = 0;
        if (v->listed && !v->in_versions && (v->item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            ticks                = filetime_ticks(&v->item.ftCreationTime);
            item                 = v->item;
            item.ftLastWriteTime = item.ftCreationTime; /* The copy is dated as the version was stored */
        } else {
            RcloneResult res = latest_earlier_version(call, ctx->where->remote, subpath, &ticks, &item);
            if (res != RCLONE_OK) return res;
        }
        if (ticks == 0 || !format_version_at(ticks, options.version_at, _countof(options.version_at))) {
            return RCLONE_ERR_INVALID_ARG;
        }
        access.options = &options;
        known          = TRUE;
    } else if (v->listed && !v->in_versions) { /* Listed in its folder as an ordinary entry */
        item  = v->item;
        known = TRUE;
    }
    if (!known) {
        RcloneResult res = rclone_stat(call->cfg->rclone_path, &access, ctx->where->remote, subpath, call->exec, &item,
                                       call->err, call->err_cap);
        if (res != RCLONE_OK) return res;
    }
    if ((item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return RCLONE_ERR_NOT_A_FILE;
    ctx->progress->total_size = ((ULONGLONG)item.nFileSizeHigh << 32) | item.nFileSizeLow;
    RcloneResult res = rclone_copy_file(call->cfg->rclone_path, &access, ctx->where->remote, subpath, ctx->local_name,
                                        ctx->overwrite, ctx->progress->total_size != 0, &item.ftLastWriteTime, WFX_RCLONE_TIMEOUT_MS,
                                        wfx_copy_progress_callback, ctx->progress, call->err, call->err_cap);
    return res;
}

int __stdcall FsGetFile(char* RemoteName, char* LocalName, int CopyFlags, RemoteInfoStruct* ri) {
    (void)RemoteName;
    (void)LocalName;
    (void)CopyFlags;
    (void)ri;
    return FS_FILE_NOTSUPPORTED;
}

static void csv_field_w(CsvText* t, const WCHAR* value) {
    int bytes  = WideCharToMultiByte(CP_UTF8, 0, value, -1, NULL, 0, NULL, NULL);
    char* utf8 = bytes > 0 ? (char*)malloc((size_t)bytes) : NULL;
    if (utf8) WideCharToMultiByte(CP_UTF8, 0, value, -1, utf8, bytes, NULL, NULL);
    else t->failed = 1;
    csv_field(t, utf8 ? utf8 : "");
    free(utf8);
}

static void csv_header(CsvText* t, const PluginConfig* cfg, const char* const* names, size_t count) {
    char separator = cfg->csv_separator;
    WCHAR list[8]  = {0};
    if (separator == '\0') { /* What Excel expects in a CSV file it opens */
        separator = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SLIST, list, (int)_countof(list)) > 0 &&
                            list[0] > L' ' && list[0] < 0x7F && list[0] != L'"'
                        ? (char)list[0]
                        : ',';
    }
    csv_begin(t, separator);
    for (size_t i = 0; i < count; ++i) csv_field(t, names[i]);
    csv_end_record(t);
}

/* `ticks` as a date and time spreadsheets recognise, in local time; empty for 0 */
static void csv_time(CsvText* t, ULONGLONG ticks) {
    char text[AS_OF_LABEL_CHARS] = "";
    if (ticks != 0 && timestamp_format_label(ticks, local_offset_at(ticks), TIMESTAMP_LABEL_TYPED, text, sizeof(text)) > 19) {
        text[19] = '\0'; /* "YYYY-MM-DD HH:MM:SS" */
    }
    csv_field(t, text);
}

/* A command column: "" where the file could not hold it literally, as it would then do something else */
static void csv_command(CsvText* t, const WCHAR* command) {
    int bytes  = WideCharToMultiByte(CP_UTF8, 0, command, -1, NULL, 0, NULL, NULL);
    char* utf8 = bytes > 0 ? (char*)malloc((size_t)bytes) : NULL;
    if (utf8) WideCharToMultiByte(CP_UTF8, 0, command, -1, utf8, bytes, NULL, NULL);
    else t->failed = 1;
    csv_field(t, utf8 && csv_literal(utf8) ? utf8 : "");
    free(utf8);
}

/* The size, path, time for rclone and command of a version of `name` in the folder `folder`; `ticks` 0: the latest */
static void csv_version_columns(CsvText* t, const ConfigCall* call, const WCHAR* remote, const WCHAR* type,
                                const WCHAR* folder, const WIN32_FIND_DATAW* item, ULONGLONG ticks, BOOL marker) {
    char bytes[32] = "";
    if (!marker) {
        snprintf(bytes, sizeof(bytes), "%llu", ((unsigned long long)item->nFileSizeHigh << 32) | item->nFileSizeLow);
    }
    csv_field(t, bytes);
    WCHAR at[RCLONE_VERSION_AT_CHARS] = {0};
    if (ticks != 0 && !marker) format_version_at(ticks, at, _countof(at));
    while (*folder == L'\\') folder++;
    size_t folder_len = wcslen(folder), cap = folder_len + MAX_PATH * 2 + 8;
    while (folder_len > 0 && folder[folder_len - 1] == L'\\') folder_len--;
    WCHAR* path    = (WCHAR*)calloc(cap, sizeof(WCHAR)); /* "<remote>:<path>" */
    WCHAR* command = (WCHAR*)calloc(PROPS_COMMAND_CHARS, sizeof(WCHAR));
    if (path && command) {
        _snwprintf_s(path, cap, _TRUNCATE, L"%ls:%.*ls%ls%ls", remote, (int)folder_len, folder,
                     folder_len > 0 ? L"\\" : L"", item->cFileName);
        const WCHAR* below = path + wcslen(remote) + 1;
        if (!marker) {
            props_command(call->cfg, call->entry, remote, type, below, wcslen(below), FALSE, at, command,
                          PROPS_COMMAND_CHARS);
        }
        for (WCHAR* p = path; *p; ++p) {
            if (*p == L'\\') *p = L'/';
        }
        csv_field_w(t, path);
        csv_field_w(t, at);
        csv_command(t, command);
    } else {
        t->failed = 1;
    }
    free(path);
    free(command);
}

/* What made_file_operation() writes */
typedef struct {
    const WfxParsedPath* where;
    const WCHAR* name; /* made_file_name() */
    const WCHAR* local_name;
    BOOL overwrite;
    BOOL real; /* The remote has an entry of that name after all */
} MadeFile;

/* versions.csv: the versions of each file that has earlier ones, the newest first; deleted.csv: each deleted file */
static RcloneResult versions_csv(const ConfigCall* call, MadeFile* ctx, CsvText* t) {
    BOOL deleted        = wcscmp(ctx->name, DELETED_CSV_NAME) == 0;
    const WCHAR* remote = ctx->where->remote;
    const WCHAR* last   = NULL;
    WCHAR* folder       = split_last(ctx->where->subpath, &last);
    if (!folder) return RCLONE_ERR_PATH_NOT_FOUND;
    RemoteType known;
    memset(&known, 0, sizeof(known));
    type_cache_get(call->entry->path, remote, &known); /* check_as_of() read it */
    RcloneVersion* list = NULL;
    size_t count        = 0;
    RcloneResult res = rclone_list_versions(call->cfg->rclone_path, call->access, remote, folder, NULL,
                                            wcscmp(known.type, L"s3") == 0, call->exec, &list, &count, call->err,
                                            call->err_cap);
    if (res == RCLONE_OK && count > 1) qsort(list, count, sizeof(RcloneVersion), compare_folder_versions);
    static const char* const version_columns[] = {"name", "version", "timestamp", "bytes",
                                                  "path", "version at", "rclone command"};
    static const char* const deleted_columns[] = {"name", "deleted", "last version", "bytes",
                                                  "path", "version at", "rclone command"};
    csv_header(t, call->cfg, deleted ? deleted_columns : version_columns, _countof(version_columns));
    for (size_t i = 0, end = 0; res == RCLONE_OK && i < count; i = end) {
        const WCHAR* name = list[i].find.cFileName;
        BOOL dir          = (list[i].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        size_t newest     = SIZE_MAX; /* The newest earlier version */
        ULONGLONG marker  = 0;        /* The newest deletion */
        for (end = i; end < count && wcscmp(list[end].find.cFileName, name) == 0 &&
                      ((list[end].find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == dir;
             ++end) {
            if (list[end].deleted) {
                marker = list[end].ticks;
            } else if (list[end].ticks != 0) {
                newest = end;
            }
        }
        BOOL latest = list[i].ticks == 0;
        BOOL listed = !dir && newest != SIZE_MAX && !(deleted && latest);
        if (listed && _wcsicmp(name, ctx->name) == 0) ctx->real = TRUE;
        if (!listed) continue;
        if (deleted) {
            const RcloneVersion* v = &list[newest];
            csv_field_w(t, name);
            csv_time(t, marker > v->ticks ? marker : 0);
            csv_time(t, v->ticks);
            csv_version_columns(t, call, remote, known.type, folder, &v->find, v->ticks, FALSE);
            csv_end_record(t);
            continue;
        }
        for (size_t k = 0; k < end - i; ++k) { /* The latest is first, the others follow from the oldest */
            const RcloneVersion* v = latest ? &list[k == 0 ? i : end - k] : &list[end - 1 - k];
            ULONGLONG time         = v->ticks;
            if (time == 0 && v->find.ftLastWriteTime.dwHighDateTime != 0xFFFFFFFF) {
                time = filetime_ticks(&v->find.ftLastWriteTime);
            }
            csv_field_w(t, name);
            csv_field(t, v->ticks == 0 ? "latest" : v->deleted ? "deleted" : "earlier");
            csv_time(t, time);
            csv_version_columns(t, call, remote, known.type, folder, &v->find, v->ticks, v->deleted);
            csv_end_record(t);
        }
    }
    free(list);
    free(folder);
    return res;
}

static const RcloneRemoteInfo* find_remote_info(const RcloneRemoteInfo* list, size_t count, const WCHAR* name) {
    for (size_t i = 0; i < count; ++i) {
        if (wcscmp(list[i].name, name) == 0) return &list[i];
    }
    return NULL;
}

/* remotes.csv: every remote of the configuration, from its settings alone */
static RcloneResult remotes_csv(const ConfigCall* call, CsvText* t) {
    RcloneRemoteInfo* list = NULL;
    size_t count           = 0;
    RcloneResult res = rclone_describe_remotes(call->cfg->rclone_path, call->access, call->exec, &list, &count,
                                               call->err, call->err_cap);
    WCHAR* command = (WCHAR*)calloc(PROPS_COMMAND_CHARS, sizeof(WCHAR));
    if (!command) t->failed = 1;
    static const char* const columns[] = {"name", "type", "leads to", "storage type", "provider", "path", "rclone command"};
    csv_header(t, call->cfg, columns, _countof(columns));
    for (size_t i = 0; res == RCLONE_OK && command && i < count; ++i) {
        const RcloneRemoteInfo *end = &list[i], *next = NULL;
        BOOL fly = FALSE;
        for (int depth = 0; depth < 16; ++depth) { /* To what everything is stored on in the end */
            fly = end->leads_to[0] == L':';
            next = end->behind[0] != L'\0' ? find_remote_info(list, count, end->behind) : NULL;
            if (!next) break;
            end = next;
        }
        WCHAR storage[RCLONE_WORD_CHARS] = {0};
        if (fly) { /* ":<type>:" */
            wcsncpy_s(storage, _countof(storage), end->leads_to + 1, _TRUNCATE);
            storage[wcscspn(storage, L":")] = L'\0';
        } else if (end->leads_to[0] != L'\0' && end->behind[0] == L'\0') { /* A local path */
            wcscpy_s(storage, _countof(storage), L"local");
        } else if (end->leads_to[0] == L'\0') {
            wcscpy_s(storage, _countof(storage), end->type);
        }
        csv_field_w(t, list[i].name);
        csv_field_w(t, list[i].type);
        csv_field_w(t, list[i].leads_to);
        csv_field_w(t, storage);
        csv_field_w(t, fly ? L"" : end->service);
        WCHAR path[MAX_PATH + 2];
        _snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls:", list[i].name);
        csv_field_w(t, path);
        RcloneStorage behind; /* Through alias and crypt only: what the options of the command apply to */
        const WCHAR* type = rclone_storage_of(list, count, list[i].name, &behind) ? behind.type : list[i].type;
        props_command(call->cfg, call->entry, list[i].name, type, L"", 0, TRUE, L"", command, PROPS_COMMAND_CHARS);
        csv_command(t, command);
        csv_end_record(t);
    }
    free(command);
    free(list);
    return res;
}

static RcloneResult made_file_operation(const ConfigCall* call, void* ctx_ptr) {
    MadeFile* ctx = (MadeFile*)ctx_ptr;
    CsvText t;
    memset(&t, 0, sizeof(t));
    RcloneResult res = wcscmp(ctx->name, REMOTES_CSV_NAME) == 0 ? remotes_csv(call, &t) : versions_csv(call, ctx, &t);
    if (res == RCLONE_OK && t.failed) res = RCLONE_ERR_OUT_OF_MEMORY;
    if (res == RCLONE_OK && !ctx->real) res = rclone_write_local_file(ctx->local_name, t.data, t.len, ctx->overwrite, NULL);
    free(t.data);
    return res;
}

int __stdcall FsGetFileW(WCHAR* RemoteName, WCHAR* LocalName, int CopyFlags, RemoteInfoStruct* ri) {
    if (!RemoteName || !LocalName || RemoteName[0] == L'\0' || LocalName[0] == L'\0') return FS_FILE_NOTFOUND;

    /* Read-only: move (delete after copy) and partial resume are unsupported */
    if ((CopyFlags & (FS_COPYFLAGS_MOVE | FS_COPYFLAGS_RESUME)) != 0) return FS_FILE_NOTSUPPORTED;
    if (ri != NULL && (ri->Attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return FS_FILE_NOTSUPPORTED;

    WfxParsedPath where;
    if (!parse_wfx_path(RemoteName, &where) ||
        (where.level != WFX_PATH_CONFIG && (where.level != WFX_PATH_REMOTE ||
                                               (!last_component(where.subpath) &&
                                                _wcsicmp(where.remote_folder, REMOTES_CSV_NAME) != 0)))) {
        return FS_FILE_NOTFOUND;
    }

    /*
     * A name legal on the remote may mean something else here ("a:b" is a stream of "a", "CON" a
     * device, "a." the file "a"), also a folder's that Total Commander created for the copy; the
     * remote keeps the name, the copy is refused
     */
    if (!config_is_plain_local_path(LocalName)) {
        log_write(L"Copy %ls refused: Windows cannot store a file named as in %ls", RemoteName, LocalName);
        return FS_FILE_WRITEERROR;
    }

    /* Total Commander calls FsGetFileW first without FS_COPYFLAGS_OVERWRITE to probe for collisions */
    DWORD local_attr = GetFileAttributesW(LocalName);
    if (local_attr != INVALID_FILE_ATTRIBUTES) {
        if ((local_attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return FS_FILE_WRITEERROR;
        if ((CopyFlags & FS_COPYFLAGS_OVERWRITE) == 0) return FS_FILE_EXISTS;
    }
    if (where.level == WFX_PATH_CONFIG) {
        return copy_config_link(where.alias, LocalName, (CopyFlags & FS_COPYFLAGS_OVERWRITE) != 0);
    }

    PluginConfig cfg;
    load_config(&cfg);
    const RcloneConfigEntry* entry = is_forget_entry_name(where.alias) ? NULL : config_find(&cfg, where.alias);
    if (!entry) {
        config_free(&cfg);
        return FS_FILE_NOTFOUND;
    }
    ConfigCheck check = check_config(&cfg, entry, RemoteName);
    if (check != CONFIG_USABLE) {
        config_free(&cfg);
        return check == CONFIG_CANCELLED ? FS_FILE_USERABORT : FS_FILE_READERROR;
    }
    if (g_ProgressProc && g_ProgressProc(g_PluginNr, RemoteName, LocalName, 0) != 0) {
        config_free(&cfg);
        return FS_FILE_USERABORT;
    }
    log_write(L"Copy %ls -> %ls%ls", RemoteName, LocalName, (CopyFlags & FS_COPYFLAGS_OVERWRITE) ? L" (overwrite)" : L"");

    WfxCopyProgressContext prog_ctx = {RemoteName, LocalName, 0};
    WfxCancelContext cancel_ctx     = {RemoteName, entry->alias};
    RcloneExecOptions exec;
    memset(&exec, 0, sizeof(exec));
    exec.timeout_ms  = WFX_RCLONE_TIMEOUT_MS;
    exec.cancel_proc = wfx_cancel_callback;
    exec.cancel_ctx  = &cancel_ctx;
    VersionName version;
    version_name_of(RemoteName, entry->path, &version);
    WCHAR* file_subpath = NULL; /* For a version: the file's path below the remote */
    const WCHAR* name   = NULL;
    if (version.candidate) file_subpath = split_last(where.subpath, &name);
    if (!file_subpath) version.candidate = FALSE;
    GetFileContext ctx = {&where, RemoteName, LocalName, (CopyFlags & FS_COPYFLAGS_OVERWRITE) != 0, &prog_ctx,
                          &version, file_subpath, where.deleted};
    WCHAR err_msg[512];
    RcloneResult res = check_as_of(&cfg, entry, &where, &exec, err_msg, _countof(err_msg));
    if (res == RCLONE_OK && version.candidate && !version.listed) {
        BOOL offered = FALSE; /* A version's name copies a version only where versions are listed */
        res = versions_offered(&cfg, entry, where.remote, &exec, &offered, NULL, err_msg, _countof(err_msg));
        version.candidate = offered;
    }
    if (res == RCLONE_OK && version.candidate && !version.listed && !where.history) {
        /* In a folder beside the file ("a.txt/latest a.txt") it is a file of its own */
        RealFileContext real = {&where, FALSE};
        res = run_with_password(&cfg, entry, where.remote, where.version_at, &exec, real_file_operation, &real, err_msg,
                                _countof(err_msg));
        if (real.found) version.candidate = FALSE;
    }
    if (res == RCLONE_OK && version.candidate && version.marker && !version.listed) {
        /* Not listed lately: listed now, as a file of such a name must not be taken for a marker */
        WfxParsedPath file      = where;
        WIN32_FIND_DATAW* items = NULL;
        size_t count            = 0;
        BOOL found              = FALSE;
        file.subpath            = file_subpath;
        res = list_versions_folder(&cfg, entry, &file, &exec, &items, &count, err_msg, _countof(err_msg));
        for (size_t i = 0; i < count && !found; ++i) found = wcscmp(items[i].cFileName, version.name) == 0;
        free(items);
        if (res == RCLONE_ERR_PATH_NOT_FOUND) res = RCLONE_OK;
        version.candidate = found;
    }
    MadeFile made = {&where, made_file_name(&where, &version), LocalName, (CopyFlags & FS_COPYFLAGS_OVERWRITE) != 0, FALSE};
    if (res == RCLONE_OK && made.name) {
        res = run_with_password(&cfg, entry, last_component(where.subpath) ? where.remote : NULL, NULL, &exec,
                                made_file_operation, &made, err_msg, _countof(err_msg));
        if (made.real) made.name = NULL; /* Copied as any other */
    }
    if (made.name) {
        /* Written, or failed: `res` */
    } else if (res == RCLONE_OK && version.candidate && version.marker && (!version.listed || version.in_versions)) {
        /*
         * A deletion marker holds no data: an empty file, its name telling what it is, dated when the
         * file was deleted. An error would stop the copy of a whole folder at each one.
         */
        FILETIME deleted;
        set_filetime_ticks(&deleted, version.ticks);
        res = rclone_write_local_file(LocalName, "", 0, (CopyFlags & FS_COPYFLAGS_OVERWRITE) != 0, &deleted);
        log_write(L"%ls is a deletion marker: written as an empty file", RemoteName);
    } else if (res == RCLONE_OK) {
        res = run_with_password(&cfg, entry, where.remote, where.version_at, &exec, get_file_operation, &ctx, err_msg,
                                _countof(err_msg));
    }
    free(file_subpath);
    version_name_free(&version);

    int ret = FS_FILE_READERROR;
    switch (res) {
        case RCLONE_OK:
            if (g_ProgressProc) g_ProgressProc(g_PluginNr, RemoteName, LocalName, 100);
            if (g_LogProc && InterlockedCompareExchange(&g_Connected, 0, 0)) { /* WFX SDK: "source -> target" */
                WCHAR done[MAX_PATH * 2 + 8];
                _snwprintf_s(done, _countof(done), _TRUNCATE, L"%ls -> %ls", RemoteName, LocalName);
                g_LogProc(g_PluginNr, MSGTYPE_TRANSFERCOMPLETE, done);
            }
            ret = FS_FILE_OK;
            break;
        case RCLONE_ERR_CANCELLED: /* Also a cancelled or empty password prompt */
            ret = FS_FILE_USERABORT;
            break;
        case RCLONE_ERR_PATH_NOT_FOUND:
        case RCLONE_ERR_NOT_A_FILE:
            if (err_msg[0] != L'\0') log_write(L"Copy %ls failed: %ls", RemoteName, err_msg);
            ret = FS_FILE_NOTFOUND;
            break;
        case RCLONE_ERR_LOCAL_WRITE:
            ret = FS_FILE_WRITEERROR;
            break;
        default:
            log_write(L"Copy %ls failed: %ls", RemoteName, err_msg);
            handle_rclone_failure(res, entry->alias, err_msg);
            ret = FS_FILE_READERROR;
            break;
    }
    config_free(&cfg);
    return ret;
}
