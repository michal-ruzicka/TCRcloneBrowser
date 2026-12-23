#pragma once
#include <windows.h>
#include <stddef.h>
#include "listing.h"

/*
 * Runs rclone.exe for the plugin: the only code that starts it. Every command is one of a fixed
 * set that reads and never writes a remote (rclone_read_version, rclone_list_remotes,
 * rclone_remote_type, rclone_list_folder, rclone_list_folder_beside_file, rclone_list_versions,
 * rclone_stat, rclone_stat_details, rclone_folders_holding, rclone_size, rclone_about,
 * rclone_alias_target, rclone_remote_service, rclone_describe_remotes, rclone_bucket_versioning,
 * rclone_copy_file); no function takes rclone arguments from its caller, so nothing in the plugin
 * can make rclone change a remote.
 */

typedef enum {
    RCLONE_OK = 0,
    RCLONE_ERR_INVALID_ARG,       /* NULL or malformed input (an unusable remote name or path) */
    RCLONE_ERR_SPAWN_FAILED,      /* rclone.exe could not be started */
    RCLONE_ERR_OUT_OF_MEMORY,     /* Heap allocation failed */
    RCLONE_ERR_PASSWORD_NEEDED,   /* The configuration is encrypted and rclone got no password */
    RCLONE_ERR_WRONG_PASSWORD,    /* rclone could not decrypt the configuration with the password */
    RCLONE_ERR_PATH_NOT_FOUND,    /* No such remote, folder or file (exit codes 3 and 4) */
    RCLONE_ERR_NOT_A_FILE,        /* rclone_copy_file: the path is a folder */
    RCLONE_ERR_CLI_FAILED,        /* Any other failure of rclone */
    RCLONE_ERR_JSON_PARSE,        /* Output that is not what rclone prints */
    RCLONE_ERR_TOO_MANY,          /* A folder with more entries than RCLONE_MAX_FOLDER_ENTRIES */
    RCLONE_ERR_LOCAL_WRITE,       /* The local destination file could not be created or written */
    RCLONE_ERR_TIMEOUT,           /* RcloneExecOptions.timeout_ms elapsed */
    RCLONE_ERR_CANCELLED          /* The cancellation callback asked to stop */
} RcloneResult;

/*
 * The oldest rclone the plugin works with. `listremotes --json` and the JSON log everywhere came with
 * 1.68.0, but the plugin is tested with the version CI pins (PINNED_RCLONE_VERSION), and the
 * maintainer chose to require exactly that rather than promise versions nobody ran it with.
 */
#define RCLONE_VERSION(major, minor, patch) ((major) * 1000000u + (minor) * 1000u + (patch))
#define RCLONE_MIN_VERSION      RCLONE_VERSION(1, 75, 1)
#define RCLONE_MIN_VERSION_TEXT L"1.75.1"

/* At most this many entries of one folder are listed (a WIN32_FIND_DATAW is about 600 bytes) */
#define RCLONE_MAX_FOLDER_ENTRIES (sizeof(void*) == 4 ? 200000u : 1000000u)

/*
 * The rclone configuration a command uses, and its password. `config_path` NULL or empty: rclone's
 * own default file. The password goes into rclone's environment, never on its command line:
 * `password` (typed in) as RCLONE_CONFIG_PASS, `password_command`
 * (a command line as rclone splits it) as RCLONE_PASSWORD_COMMAND. Every RCLONE_* variable Total
 * Commander was started with is left out: rclone reads each RCLONE_<FLAG> as its --<flag> option
 * and RCLONE_CONFIG_<REMOTE>_<KEY> as a remote, and the plugin uses only the configuration file.
 */
typedef struct RcloneOptions RcloneOptions;
typedef struct {
    const WCHAR* config_path;
    const WCHAR* password;
    const WCHAR* password_command;
    const RcloneOptions* options; /* The plugin's settings for this run; NULL: none */
} RcloneAccess;

/* Upper bound of RcloneOptions.drive_export_formats, terminator included */
#define RCLONE_EXPORT_FORMATS_CHARS 64
/* RcloneOptions.version_at: "YYYY-MM-DDTHH:MM:SS.mmm999999Z" and its terminator */
#define RCLONE_VERSION_AT_CHARS 31

/*
 * The plugin's own settings for one rclone run ([Config: <alias>] of TCRcloneBrowser.ini). Each
 * field maps to one fixed rclone option, written by rclone_cli.c alone: the INI never passes
 * options of its own. A zeroed structure with low_level_retries -1 changes nothing.
 */
struct RcloneOptions {
    BOOL server_modtime;     /* --use-server-modtime: the time an object was stored, read with the listing */
    BOOL no_modtime;         /* lsjson --no-modtime: no time at all (wins over server_modtime) */
    DWORD connect_timeout_s; /* --contimeout <n>s; 0: rclone's default */
    int low_level_retries;   /* --low-level-retries <n>; negative: rclone's default */
    BOOL drive_skip_gdocs;     /* --drive-skip-gdocs */
    BOOL drive_skip_shortcuts; /* --drive-skip-shortcuts */
    BOOL drive_shared_with_me; /* --drive-shared-with-me */
    BOOL drive_trashed_only;   /* --drive-trashed-only */
    WCHAR drive_export_formats[RCLONE_EXPORT_FORMATS_CHARS]; /* --drive-export-formats: letters, digits and ',' only;
                                                                empty: rclone's default */
    WCHAR version_at[RCLONE_VERSION_AT_CHARS]; /* --s3-version-at and --b2-version-at, UTC as
                                                  "YYYY-MM-DDTHH:MM:SS.mmm999999Z" (nothing else is
                                                  passed, timestamp_format_rclone): the objects as
                                                  they were then; empty: now */
    BOOL versions; /* --s3-versions --b2-versions: earlier versions listed too (never with version_at,
                      which rclone refuses; rclone_list_versions sets it) */
    BOOL versions_deleted; /* --s3-version-deleted: with `versions` only (refused otherwise), S3's
                              deletion markers listed as versions of size 0. As of a time rclone
                              would list a file deleted then as an empty one: never with version_at. */
};

/* Polled about every 100 ms while rclone runs; TRUE stops it (RCLONE_ERR_CANCELLED) */
typedef BOOL (*RcloneCancelProc)(void* user_data);

/* rclone_copy_file: the bytes written so far; TRUE stops the copy (RCLONE_ERR_CANCELLED) */
typedef BOOL (*RcloneCopyProgressProc)(ULONGLONG bytes_written, void* user_data);

/*
 * Optional consumer of the child's stdout, called with each complete line (without its line
 * break, not NUL-terminated) as soon as it arrives, and with the last line once the child has
 * exited. Anything but RCLONE_OK stops the child and becomes the command's result.
 */
typedef RcloneResult (*RcloneLineProc)(const char* line, size_t len, void* user_data);

typedef struct {
    DWORD timeout_ms;             /* Maximum run time in milliseconds (0 = unlimited) */
    RcloneCancelProc cancel_proc; /* Optional cancellation poll callback */
    void* cancel_ctx;
    RcloneLineProc line_proc;     /* Optional: stdout goes here line by line and is not kept */
    void* line_ctx;
} RcloneExecOptions;

/* The streams and exit status of one rclone run; stderr carries rclone's JSON log (--use-json-log) */
typedef struct {
    char* output;             /* Heap, NUL-terminated stdout (never NULL after a run) */
    size_t length;
    char* error_output;       /* Heap, NUL-terminated stderr */
    size_t error_length;
    DWORD exit_code;
    WCHAR error_message[512]; /* Why it failed, for the user (always terminated) */
} RcloneCommandOutput;

/*
 * Quotes one command-line argument following the CommandLineToArgvW rules (embedded quotes and
 * backslashes preceding quotes are escaped). Returns a heap string to release with free().
 */
WCHAR* rclone_quote_arg(const WCHAR* arg);

/*
 * Describes characters in a password that are easy to enter by mistake and impossible to see in a
 * password field: a leading or trailing space, tab, line break or invisible character, and line
 * breaks, tabs, control, non-breaking, unusual space or zero-width characters anywhere inside
 * (ordinary inner spaces are normal in passphrases and not reported). Writes a phrase such as
 * "ends with a space; contains a tab" to `out` and returns TRUE, or returns FALSE (empty `out`)
 * when there is nothing to report. The text never contains the password's own characters.
 */
BOOL rclone_describe_password(const WCHAR* password, WCHAR* out, size_t cap);

/*
 * The rclone path of `subpath` on `remote`: "<remote>:" and the components of `subpath` (L"" or
 * "\a\b", as Total Commander writes paths) joined with '/'. FALSE when the remote name is not one
 * the plugin passes to rclone (listing_remote_name_valid) or a component is not a usable name
 * (listing_name_usable), so neither an on-the-fly remote nor ".." ever reaches rclone.
 */
BOOL rclone_remote_path(const WCHAR* remote, const WCHAR* subpath, WCHAR* out, size_t cap);

/*
 * Runs `rclone_exe <global options> args` hidden, stdin NUL, with `access` (NULL: no configuration
 * at all, for `version`). The global options are always "--config <file>" (when set),
 * "--ask-password=false" and "--use-json-log". `rclone_exe` must be an absolute path of a Windows
 * program; `args` must already be quoted. Release `out_result` with rclone_free_command_output().
 */
RcloneResult rclone_exec_command(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* args,
    const RcloneExecOptions* options,
    RcloneCommandOutput* out_result
);

void rclone_free_command_output(RcloneCommandOutput* result);

/*
 * Runs `rclone version` and stores the version of its first line ("rclone v1.75.1", a suffix such
 * as "-beta..." ignored) as RCLONE_VERSION() in *out_version. RCLONE_ERR_JSON_PARSE, with the first
 * line in `out_error_msg`, when the output does not start like that.
 */
RcloneResult rclone_read_version(
    const WCHAR* rclone_exe,
    const RcloneExecOptions* options,
    unsigned* out_version,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/*
 * Runs `rclone listremotes --json` and returns the remotes of the configuration file as listed
 * folders (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY, no date), in rclone's order. Release
 * `*out_items` with free().
 */
RcloneResult rclone_list_remotes(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/* Upper bound of rclone_remote_type's type and rclone_bucket_versioning's status, terminator included */
#define RCLONE_WORD_CHARS 32

/*
 * Runs `rclone listremotes --json` and stores the type of `remote` ("s3", "b2", "crypt"...: lower
 * case letters and digits only) in `out_type` (RCLONE_WORD_CHARS). RCLONE_ERR_PATH_NOT_FOUND when
 * the configuration file has no such remote, RCLONE_ERR_JSON_PARSE for a type of other characters.
 */
RcloneResult rclone_remote_type(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    WCHAR* out_type,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/*
 * What an alias remote leads to: `rclone backend features -- <remote>:` connects to it and prints
 * the remote behind it, through further aliases too (alias.go returns that remote's own Fs), and
 * its features. It changes nothing and, unlike `config show` or `config dump`, prints no secret.
 * `out_name` (MAX_PATH) gets that remote's name in the configuration ("" for one defined on the fly),
 * `out_type` (RCLONE_WORD_CHARS) its type, `out_bucket` (MAX_PATH) the bucket or
 * first folder the alias starts in, "" for none.
 */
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
);

/* Upper bound of rclone_remote_service's value, terminator included */
#define RCLONE_SERVICE_CHARS 64

/*
 * The setting that tells which service a remote of type `type` uses, for the user: "provider"
 * (s3), "vendor" (webdav), "drive type" (onedrive); NULL for the other types
 */
const WCHAR* rclone_service_label(const WCHAR* type);

/*
 * That setting of `remote` ("Ceph", "nextcloud"...) into `out_value` (RCLONE_SERVICE_CHARS), "" when
 * it is not set: `rclone config redacted -- <remote>`, which prints the remote's settings with XXX
 * for the secret ones. rclone does not promise to know them all, so only this one line is kept, and
 * only if it is a plain word; the rest is neither stored nor logged.
 */
RcloneResult rclone_remote_service(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    const WCHAR* type,
    WCHAR* out_value,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/* A remote as its settings describe it (rclone_describe_remotes) */
typedef struct {
    WCHAR name[MAX_PATH];
    WCHAR type[RCLONE_WORD_CHARS];
    WCHAR leads_to[MAX_PATH]; /* The remote an alias, crypt... stores on, its "remote" setting: "<name>:<path>",
                                 "<name>:" for one with options, ":<type>:" for one defined on the fly, or a local path; "": none */
    BOOL path_cut;            /* leads_to is without the path the setting has */
    WCHAR behind[MAX_PATH];   /* The name in leads_to, when it is one of the configuration */
    WCHAR service[RCLONE_SERVICE_CHARS]; /* As rclone_remote_service() */
} RcloneRemoteInfo;

/*
 * Every remote of the configuration file with a usable name, in its order, by one run of
 * `rclone config redacted`: the settings with XXX for the secret ones. rclone does not promise to
 * know them all, so of the output only the type, the service and where it leads to are kept, the
 * last without the options a connection string may hold. Connects to nothing. free() `*out`.
 */
RcloneResult rclone_describe_remotes(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    RcloneRemoteInfo** out,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/* Where a remote stores its files in the end (rclone_storage_of) */
typedef struct {
    WCHAR name[MAX_PATH]; /* The remote of the configuration, "": defined on the fly, or a local folder */
    WCHAR type[RCLONE_WORD_CHARS];
    WCHAR bucket[MAX_PATH]; /* The first component of the path there (S3, B2: the bucket); "": none, or not known */
} RcloneStorage;

/*
 * Follows `remote` through alias and crypt remotes, of any depth, to the one they store on, among
 * the `count` remotes of `list` (rclone_describe_remotes). Not through other types: chunker, union...
 * do not list the versions of files as they are. A remote of another type is its own storage. FALSE
 * when it cannot be told: a remote not in the list, a loop.
 */
BOOL rclone_storage_of(const RcloneRemoteInfo* list, size_t count, const WCHAR* remote, RcloneStorage* out);

/*
 * Reads whether the S3 bucket `bucket` (one path component; NULL: the one the alias `remote` starts
 * in, the path is then only "<remote>:") of `remote` keeps earlier versions:
 * `rclone backend versioning -- <remote>:<bucket>`, with nothing after it. The same backend command
 * *sets* versioning when given one more argument (rclone 1.75.1, setGetVersioning: writes only with
 * exactly one), which is why the command line is fixed here and nothing is ever appended. The
 * status ("Enabled", "Suspended", "Unversioned": letters only, quotes rclone may print removed) goes
 * to `out_status` (RCLONE_WORD_CHARS). RcloneOptions.version_at is not passed to it.
 */
RcloneResult rclone_bucket_versioning(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const RcloneExecOptions* options,
    const WCHAR* remote,
    const WCHAR* bucket,
    WCHAR* out_status,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/*
 * Writes `data` as the local file `local_dest_path` dated `mtime` (NULL: now), as rclone_copy_file
 * writes a copy: a temporary file beside it that replaces it when complete, an existing file only
 * with `overwrite`. RCLONE_ERR_LOCAL_WRITE when that fails. For files the plugin makes itself.
 */
RcloneResult rclone_write_local_file(
    const WCHAR* local_dest_path,
    const void* data,
    size_t len,
    BOOL overwrite,
    const FILETIME* mtime
);

/* One version of a file (rclone_list_versions) */
typedef struct {
    WIN32_FIND_DATAW find; /* As rclone_list_folder lists it, the file's own name in cFileName */
    ULONGLONG ticks;       /* When the version was stored (FILETIME ticks, UTC); 0: the latest version
                              (and a folder) */
    BOOL deleted;          /* A deletion marker (S3): the file was deleted at `ticks` */
} RcloneVersion;

/*
 * The versions of the file `file_name` in the folder `folder` (rclone_remote_path) of an S3 or B2
 * remote: `rclone lsjson --s3-versions --b2-versions --no-mimetype -- <remote>:<folder>`, the run's
 * options otherwise, except that version_at is never passed (rclone refuses both) and the times
 * are the server's (--use-server-modtime unless no_modtime: else S3 reads every version with a
 * HEAD request). Only entries listing_version_of() takes for `file_name` are kept, in rclone's
 * order; *out_items (free()) is NULL when there are none. A remote of another type lists no
 * earlier versions, only the latest.
 *
 * `file_name` NULL: every entry of the folder, each file's versions under the file's own name
 * (listing_version_split) and its folders (ticks 0).
 *
 * `with_deleted` (S3): the same listing again with --s3-version-deleted, and the entries only that
 * one has - earlier versions of size 0 - appended as deletion markers (RcloneVersion.deleted).
 * rclone shows a marker as an empty version; a listing without them tells them apart. A version
 * of size 0 stored between the two listings would be taken for a marker.
 */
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
);

/*
 * Runs `rclone lsjson -- <remote>:<subpath>` (rclone_remote_path) and returns its entries, read line
 * by line as rclone prints them (ListingStream). Folders get FILE_ATTRIBUTE_DIRECTORY, every entry
 * FILE_ATTRIBUTE_READONLY; an unknown size is 0, an unknown time Total Commander's "no date"
 * marker. Entries whose name cannot be a path component are left out. Release `*out_items` with
 * free(). Note that rclone lists a file given as `subpath` as a folder holding only itself.
 */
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
);

/*
 * rclone_list_folder() of a folder that has a file of the same name beside it (S3 and the like hold
 * "a.txt" and "a.txt/b"): there rclone lists the file, so the folder is read through the one above.
 * No entries: there is only the file. rclone_list_versions() and rclone_folders_holding() find that
 * out themselves.
 */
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
);

/* What rclone_folders_holding() looks for below a folder */
typedef enum {
    RCLONE_HOLDS_ANYTHING, /* What is there at the options' version_at */
    RCLONE_HOLDS_DELETED,  /* A deleted file: an earlier version without a latest */
    RCLONE_HOLDS_EARLIER   /* A file with an earlier version */
} RcloneHolds;

/*
 * Which folders among `items` (rclone_list_folder or rclone_list_versions of the same folder)
 * hold something: holds[i] becomes TRUE for those. rclone lists the S3 and B2 folders of an earlier
 * time, and with versions, by any version ever stored below them, also by later or deleted ones.
 *
 * Runs `rclone lsjson -R --no-modtime -- <remote>:<subpath>`, which lists everything below, and
 * stops it once every folder is found; with the versions for all but RCLONE_HOLDS_ANYTHING.
 * RCLONE_ERR_TIMEOUT after options->timeout_ms: a folder
 * not found until then may still hold something.
 */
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
);

/*
 * Runs `rclone lsjson --stat -- <remote>:<subpath>`: what `subpath` is. `out_item->cFileName` is
 * the name rclone reports (empty for the remote's root).
 */
RcloneResult rclone_stat(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    WIN32_FIND_DATAW* out_item,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/* Upper bound of rclone_stat_details's text, terminator included */
#define RCLONE_DETAILS_BYTES (16u * 1024u)

/*
 * What `subpath` of `remote` is, with what the remote stores about it: `rclone lsjson --stat
 * --metadata [--hash] -- <remote>:<subpath>`, as listing_format_details() writes it (UTF-8 lines)
 * into `out_text` (`text_capacity` bytes, RCLONE_DETAILS_BYTES is enough). `hashes` only where the
 * remote stores them: elsewhere (local disks, SFTP) rclone would read the whole file to compute them.
 */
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
);

/* What `rclone size` counts */
typedef struct {
    ULONGLONG count;    /* Files */
    ULONGLONG bytes;    /* Their size */
    ULONGLONG sizeless; /* Files of unknown size (Google Docs...), not in `bytes` */
} RcloneSize;

/*
 * The files below the folder `subpath` of `remote` and their size: `rclone size --json --
 * <remote>:<subpath>`, which lists every folder below it (as long as that takes; the run's
 * options apply, version_at too: the size as of that time).
 */
RcloneResult rclone_size(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const WCHAR* subpath,
    const RcloneExecOptions* options,
    RcloneSize* out_size,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/*
 * The space of `remote` as the remote tells it (quota, used, free...): `rclone about --json --
 * <remote>:`. Many remotes (S3, B2) tell nothing: rclone fails, saying so.
 */
RcloneResult rclone_about(
    const WCHAR* rclone_exe,
    const RcloneAccess* access,
    const WCHAR* remote,
    const RcloneExecOptions* options,
    ListingAbout* out_about,
    WCHAR* out_error_msg,
    size_t err_capacity
);

/*
 * Copies the file `subpath` of `remote` (`rclone cat -- <remote>:<subpath>`) to `local_dest_path`,
 * streaming rclone's stdout in 64 KB chunks. `rclone cat` writes every file below a folder, so the
 * caller must know that `subpath` is a file.
 *
 * - Data goes to a temporary file (`<target dir>\~rc<thread id>.tmp`, CREATE_NEW) that replaces
 *   `local_dest_path` only after rclone exited with code 0. On any failure or cancellation the
 *   temporary file is deleted and a pre-existing `local_dest_path` is left untouched.
 * - The temporary file is created only once rclone emits its first byte (or exits with code 0 for
 *   a 0-byte file), so a refused password or a missing path never touches the local disk.
 * - If `overwrite` is FALSE and `local_dest_path` exists (or is a directory), returns
 *   RCLONE_ERR_LOCAL_WRITE before rclone is started.
 * - If `mtime` is non-NULL and not the "unknown time" marker, it is applied to the new file.
 * - `expect_data`: the file was listed with a size above 0. rclone exits 0 without a byte when the
 *   object is gone on a bucket remote (cat of a path that is no object lists it as an empty
 *   folder), so then the result is RCLONE_ERR_PATH_NOT_FOUND and the target stays untouched.
 * - `timeout_ms` is an INACTIVITY timeout (no byte on stdout/stderr for that long; 0 = unlimited).
 * - `progress_proc` is invoked at most every ~100 ms with the cumulative byte count.
 */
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
);
