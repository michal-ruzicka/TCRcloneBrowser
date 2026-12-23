#pragma once
#include <windows.h>
#include <stddef.h>

/* Configuration file name and default binary name */
#define CONFIG_INI_FILENAME       L"TCRcloneBrowser.ini"
#define CONFIG_USER_SUBDIR        L"GHISLER"   /* Total Commander's settings folder under %APPDATA% */
#define CONFIG_DEFAULT_RCLONE_EXE L"rclone.exe"
#define CONFIG_DEFAULT_ROOT_NAME  L"TCRcloneBrowser"  /* Network Neighborhood name without [Settings] RootName */
#define CONFIG_DEFAULT_ALIAS      L"DefaultConfig" /* The one folder without [Configs]: rclone's own configuration file */
#define CONFIG_DEFAULT_PASSWORD_TIMEOUT_S 1800u  /* [Settings] PasswordTimeoutSeconds default: 30 min */
#define CONFIG_DEFAULT_LISTING_CACHE_S    300u   /* [Settings] ListingCacheSeconds default */
#define CONFIG_MAX_PATH           1024
#define CONFIG_ERROR_CHARS        512   /* RcloneConfigEntry.settings_error, PluginConfig.rclone_path_error */
#define CONFIG_MAX_INI_BYTES      (4 * 1024 * 1024)  /* A larger TCRcloneBrowser.ini is not read */

/* The section with a configuration's own settings: "[Config: <alias>]" */
#define CONFIG_SECTION_PREFIX L"Config:"

/**
 * One rclone configuration file: a line "<alias>=<path>" of [Configs] in TCRcloneBrowser.ini,
 * with the settings of its [Config: <alias>] section. The plugin INI names files and programs
 * only, never a secret and never a remote: those stay in the rclone configuration file, which the
 * user can encrypt.
 */
typedef struct {
    WCHAR alias[MAX_PATH];                    /* Folder name at the plugin root "\" */
    WCHAR path[CONFIG_MAX_PATH];              /* The rclone.conf, full path; empty: rclone's default file */
    WCHAR password_command[CONFIG_MAX_PATH];  /* PasswordCommand as rclone splits it; empty when not set */
    WCHAR server_modtime[CONFIG_MAX_PATH];    /* ServerModTime: remote name patterns separated by ',' ("*":
                                                 all); empty: none. See config_remote_matches() */
    WCHAR no_modtime[CONFIG_MAX_PATH];        /* NoModTime: patterns as server_modtime */
    DWORD connect_timeout_s;                  /* ConnectTimeoutSeconds; 0: rclone's default */
    int low_level_retries;                    /* LowLevelRetries; -1: rclone's default */
    BOOL drive_skip_gdocs;                    /* DriveSkipGdocs */
    BOOL drive_skip_shortcuts;                /* DriveSkipShortcuts */
    BOOL drive_shared_with_me;                /* DriveSharedWithMe */
    BOOL drive_trashed_only;                  /* DriveTrashedOnly */
    WCHAR drive_export_formats[64];           /* DriveExportFormats: letters, digits and ','; empty: default */
    BOOL version_at_auto;                     /* VersionAt not given: offered for remotes of type s3 and b2 */
    WCHAR version_at[CONFIG_MAX_PATH];        /* VersionAt: patterns as server_modtime, any type ("": none) */
    WCHAR settings_error[CONFIG_ERROR_CHARS]; /* Why the configuration cannot be used (an unusable path or
                                                 setting); its folder then shows this. Empty when fine */
} RcloneConfigEntry;

/**
 * Complete parsed plugin configuration.
 */
typedef struct {
    WCHAR ini_path[CONFIG_MAX_PATH];     /* Full path to the active TCRcloneBrowser.ini */
    WCHAR rclone_path[CONFIG_MAX_PATH];  /* Resolved full path of rclone.exe; bare name if not found */
    WCHAR rclone_path_error[CONFIG_ERROR_CHARS]; /* Why rclone.exe was not found; empty if it was */
    WCHAR root_name[MAX_PATH];           /* [Settings] RootName, or CONFIG_DEFAULT_ROOT_NAME */
    WCHAR log_path[CONFIG_MAX_PATH];     /* [Logging] LogPath as written (unexpanded); empty = off */
    DWORD password_timeout_s;            /* [Settings] PasswordTimeoutSeconds; 0 = keep until exit */
    BOOL password_timeout_reset_on_use;  /* [Settings] PasswordTimeoutResetOnUse (default FALSE) */
    DWORD listing_cache_s;               /* [Settings] ListingCacheSeconds: how long a listing tells files from folders */
    char csv_separator;                  /* [Settings] CsvSeparator: , ; | or tab; 0: the Windows list separator */
    BOOL connection_log;                 /* [Settings] ConnectionLog: Total Commander's connections toolbar (default TRUE) */
    RcloneConfigEntry* configs;          /* Heap: [Configs] in file order, or the one CONFIG_DEFAULT_ALIAS entry */
    size_t config_count;
} PluginConfig;

/**
 * Sets the plugin directory explicitly (used by DllMain or unit tests).
 */
void config_set_plugin_dir(const WCHAR* dir_path);

/**
 * Resolves and stores the directory containing the given DLL module handle.
 */
void config_set_plugin_dir_from_module(HMODULE hModule);

/**
 * Remembers the folder of DefaultIniName from FsSetDefaultParams: Total Commander's own settings
 * folder, the one holding wincmd.ini. Only the folder is used, the file named there is shared by
 * all file system plugins. NULL or a path that is not absolute forgets it.
 */
void config_set_tc_default_ini(const char* default_ini_name);

/**
 * Returns the currently configured plugin directory (empty string if unset).
 */
const WCHAR* config_get_plugin_dir(void);

/**
 * Builds the per-user INI path %APPDATA%\GHISLER\TCRcloneBrowser.ini (whether or not it exists).
 * Returns FALSE when %APPDATA% is not set.
 */
BOOL config_get_user_ini_path(WCHAR* out_path, size_t out_capacity);

/**
 * Resolves the active TCRcloneBrowser.ini. The first existing file is used in full (no merging):
 * 1. <folder of wincmd.ini>\TCRcloneBrowser.ini - Total Commander's own settings folder.
 * 2. %APPDATA%\GHISLER\TCRcloneBrowser.ini - per-user override.
 * 3. <plugin_dir>\TCRcloneBrowser.ini - system-wide file (the plugin ships only a sample of it).
 *
 * Returns TRUE if an existing INI file was found at out_path, or FALSE when neither file exists
 * (in which case out_path receives the plugin-directory path, if known).
 */
BOOL config_resolve_ini_path(WCHAR* out_path, size_t out_capacity);

/**
 * Resolves the full path of rclone.exe.
 *
 * A non-empty [Settings] RclonePath in ini_path (first occurrence) is used or nothing is: with
 * environment variables expanded, a full path must name an existing file, a relative one
 * ("tools\rclone.exe") is taken from the plugin directory, and a bare name ("rclone-custom", ".exe"
 * added when there is no extension) is looked up in the plugin directory, then in PATH. Drive- or
 * root-relative values ("C:rclone.exe", "\tools\rclone.exe") and over-long ones are refused.
 * Nothing else is tried when the configured binary is missing, so the user never runs a different
 * rclone.exe without knowing it.
 *
 * Without RclonePath: <plugin_dir>\rclone.exe, then rclone.exe in the absolute PATH entries. The
 * current directory is never searched.
 *
 * Returns TRUE with the full path in out_path. Otherwise out_path receives the bare "rclone.exe"
 * (which rclone_exec_command refuses to run) and `error` (optional) a message for the user that
 * names the setting, the INI file and the path that was tried.
 */
BOOL config_resolve_rclone_path(
    const WCHAR* ini_path,
    WCHAR* out_path,
    size_t out_capacity,
    WCHAR* error,
    size_t error_capacity
);

/*
 * TRUE for "X:\..." and "\\server\..." (also "\\?\..."): a path that does not depend on the
 * current drive or directory. Relative, drive-relative ("C:x") and root-relative ("\x") paths
 * would follow the Total Commander panel and are never used for executables or files.
 */
BOOL config_is_absolute_path(const WCHAR* p);

/*
 * TRUE when Windows stores a file under exactly the last component of `path` (both separators
 * count). Names from other systems may be legal there but not here: "a:b" would write the
 * alternate data stream "b" of the file "a", "CON", "NUL.txt" or "COM1" a device, "a." or "a "
 * the file "a", and <>"|?* or control characters make Win32 fail. All of them are refused.
 */
BOOL config_is_plain_file_name(const WCHAR* path);

/*
 * TRUE when `path` is absolute ("X:\", "\\server\share\", or either behind "\\?\") and every
 * component below its root passes config_is_plain_file_name(), the folders too: a remote folder
 * "a." or "a " would otherwise be merged into the local "a", "a:b" be a stream, "CON" a device.
 * Bidi embeddings, overrides and isolates are refused in every component, as a name that shows
 * as another ("x\u202Etxt.exe" as "xexe.txt").
 */
BOOL config_is_plain_local_path(const WCHAR* path);

/**
 * Loads the configuration from a specific INI file path. Every key's first occurrence wins, and a
 * value that cannot be used keeps the default:
 * - [Settings] RclonePath: config_resolve_rclone_path().
 * - [Settings] RootName: a folder name, default CONFIG_DEFAULT_ROOT_NAME.
 * - [Settings] PasswordTimeoutSeconds: decimal seconds, 0 = no timeout, default
 *   CONFIG_DEFAULT_PASSWORD_TIMEOUT_S; PasswordTimeoutResetOnUse: yes/no, true/false, on/off, 1/0,
 *   default no.
 * - [Settings] ListingCacheSeconds: decimal seconds, default CONFIG_DEFAULT_LISTING_CACHE_S.
 * - [Settings] ConnectionLog: no/false/off/0 turn it off, anything else leaves it on.
 * - [Logging] LogPath: as written, empty = off.
 * - [Configs] <alias>=<path>: one folder per line, in file order (a repeated alias keeps its first
 *   line). The path is expanded (%APPDATA%) and is a full path or one relative to the plugin
 *   folder; one that is missing or unusable sets the entry's settings_error. Without any line the
 *   configuration has one entry, CONFIG_DEFAULT_ALIAS, with an empty path: rclone's default file.
 * - [Config: <alias>] (CONFIG_SECTION_PREFIX; the alias compared ignoring case; sections for an
 *   alias that is not configured are ignored):
 *   - PasswordCommand: a program rclone runs to get the password (--password-command), with
 *     environment variables expanded (%RCLONE_PASSWORD_COMMAND% takes over rclone's own). A value
 *     without '"' that names an existing file is that program (passed in double quotes); else a
 *     command line as rclone splits it: fields separated by single spaces, a field with spaces in
 *     double quotes, a quote inside them doubled, and the program a full path that exists or a
 *     bare name. Quotes the INI file put around the whole value are removed like any value's,
 *     unless the value holds that quote inside.
 *   - ServerModTime: the remotes whose runs get --use-server-modtime (rclone shows the time an
 *     object was stored on the server instead of the modification time kept in its metadata,
 *     which S3 and Swift can only read with a request per file). yes/true/on/1: all remotes
 *     ("*"); no/false/off/0 or empty: none; anything else: remote name patterns separated by
 *     ',' (spaces around them ignored), '*' any run of characters, '?' one character, case
 *     ignored. Too long a value is an error.
 *   - NoModTime: the remotes whose listings get lsjson --no-modtime (no time at all), patterns as
 *     ServerModTime; wins over it.
 *   - ConnectTimeoutSeconds: 1-86400, rclone --contimeout; LowLevelRetries: 0-100, rclone
 *     --low-level-retries. Another value is an error.
 *   - DriveSkipGdocs, DriveSkipShortcuts, DriveSharedWithMe, DriveTrashedOnly: yes/true/on/1 add
 *     the --drive-* option of that name. DriveExportFormats: --drive-export-formats, spaces
 *     dropped; anything but letters, digits and ',' (or more than 63 characters) is an error.
 *   - VersionAt: the remotes Alt+Enter offers to show as of an earlier time (rclone
 *     --s3-version-at / --b2-version-at), patterns as ServerModTime, for remotes of any type (a
 *     union over S3 or B2); no: none. Not given (or empty): remotes of type s3 and b2, and alias
 *     and crypt remotes over one.
 *   An unusable value sets the entry's settings_error. rclone itself has no other way than a
 *   command to read the password, so the plugin offers none either (no password file).
 * Returns TRUE when the INI file was read. Caller must release allocated resources via config_free().
 */
BOOL config_load_from_file(const WCHAR* ini_path, PluginConfig* out_config);

/**
 * Resolves the active INI file path and loads it, and applies its [Logging] LogPath to the
 * diagnostic log (log_configure), so logging follows the INI without a restart.
 * Caller must release allocated resources via config_free().
 */
BOOL config_load(PluginConfig* out_config);

/**
 * Finds a configuration by its alias (case-insensitive). Returns NULL if not found.
 */
const RcloneConfigEntry* config_find(const PluginConfig* config, const WCHAR* alias);

/*
 * TRUE when `remote` (a remote name; NULL or empty: none, as for listremotes) matches one of
 * `patterns` (ServerModTime, NoModTime: separated by ',', see config_wildcard_match)
 */
BOOL config_remote_matches(const WCHAR* patterns, const WCHAR* remote);

/*
 * TRUE when `name` matches `pattern` (L'*' any run of characters, L'?' one character, compared
 * ignoring case), in time proportional to their lengths' product at worst, without recursion
 */
BOOL config_wildcard_match(const WCHAR* pattern, size_t pattern_len, const WCHAR* name);

/**
 * Frees the configuration entries and zeroes the structure.
 */
void config_free(PluginConfig* config);
