#pragma once
#include <stddef.h>
#include <stdint.h>

/*
 * What rclone prints about a remote, parsed strictly: `rclone lsjson` (one folder), `rclone lsjson
 * --stat` (one file or folder) and `rclone listremotes --json` (the remotes of a configuration).
 *
 * Portable C11 with no Win32 dependency, so it can be tested and fuzzed on any platform; rclone_cli.c
 * turns the items into Total Commander's WIN32_FIND_DATAW.
 */

/* Longest name kept, in bytes of UTF-8: 255 UTF-16 units (MAX_PATH - 1) take at most 3 bytes each */
#define LISTING_NAME_BYTES (255 * 3 + 1)

/* "unknown" for ListingItem.size and .mtime */
#define LISTING_SIZE_UNKNOWN UINT64_MAX
#define LISTING_TIME_UNKNOWN 0u

typedef struct {
    char name[LISTING_NAME_BYTES]; /* UTF-8, one path component (listing_name_usable) */
    uint64_t size;                 /* Bytes, or LISTING_SIZE_UNKNOWN (rclone's -1: Google Docs, folders) */
    uint64_t mtime;                /* FILETIME ticks (UTC), or LISTING_TIME_UNKNOWN */
    int is_dir;
    int nested;                    /* In a recursive listing: not directly in the folder listed */
} ListingItem;

typedef enum {
    LISTING_OK = 0,
    LISTING_SKIP,    /* A valid item that is not listed: a name that cannot be a path component */
    LISTING_BAD_JSON /* Not what rclone prints: the whole output is refused */
} ListingStatus;

/*
 * One item of `rclone lsjson` output as a JSON object ({"Path":...,"Name":...,"Size":...,
 * "ModTime":...,"IsDir":...}, also from `lsjson --stat`). "Name" (a string) and "IsDir" (true or
 * false) are required; a "Size" that is not a non-negative integer and a "ModTime" that is not an
 * RFC 3339 timestamp are unknown. LISTING_SKIP for a name listing_name_usable() refuses.
 */
ListingStatus listing_parse_item(const char* json, size_t len, ListingItem* out);

/*
 * `rclone lsjson` prints a JSON array with one item per line: "[", then each item followed by a
 * comma except the last, then "]". ListingStream reads that line by line, so a folder of a
 * million objects never has to be held as one document; anything else - an item before "[", text
 * after "]", a missing comma, two items on a line - fails the listing.
 */
typedef struct {
    int state; /* 0: before "[", 1: items (or "]"), 2: after an item without comma, 3: after "]" */
} ListingStream;

/* Starts reading a new listing */
void listing_stream_init(ListingStream* s);

/*
 * Reads one line (without its line break; a trailing '\r' is ignored). LISTING_OK with `*out`
 * filled when the line held an item to list, LISTING_SKIP for a line holding no item to list
 * ("[", "]", a blank line, an item with an unusable name), LISTING_BAD_JSON when the output is not
 * a listing.
 */
ListingStatus listing_stream_line(ListingStream* s, const char* line, size_t len, ListingItem* out);

/* Longer paths of listing_stream_entry() are cut: S3 and B2 allow 1024 bytes, rclone may write one as three */
#define LISTING_PATH_BYTES 4096

/* An item of a recursive listing (`rclone lsjson -R`) */
typedef struct {
    char path[LISTING_PATH_BYTES];  /* Below the folder listed, '/' between components */
    int path_cut;                   /* The path was longer */
    char first[LISTING_NAME_BYTES]; /* Its first component; "" when that is longer */
    int nested;                     /* The path has more than one component */
    int is_dir;
} ListingEntry;

/* listing_stream_line() for a recursive listing: LISTING_OK for an item, whatever its name */
ListingStatus listing_stream_entry(ListingStream* s, const char* line, size_t len, ListingEntry* out);

/*
 * Makes the path of `e` one below the folder `folder` (UTF-8) of those listed; 0, `e` unchanged, when
 * it is not in it
 */
int listing_entry_below(ListingEntry* e, const char* folder);

/*
 * For `rclone lsjson -R --s3-versions` (or --b2-versions), which lists a file's latest version
 * and then its earlier ones: 1 when `e` is an earlier version of a file whose latest is not listed,
 * that is a deleted file. `latest` (LISTING_PATH_BYTES, "" at first) keeps the last latest version
 * between the calls.
 */
int listing_entry_deleted(const ListingEntry* e, char* latest);

/* 1 when `e` is an earlier version of a file, as rclone names it */
int listing_entry_earlier(const ListingEntry* e);

/* TRUE (1) when the stream ended after "]": a complete listing */
int listing_stream_complete(const ListingStream* s);

/*
 * Calls `proc` with the name and type of every remote in `rclone listremotes --json` output (an
 * array of objects with a string "name"; "type", such as "s3", is "" when missing or not a
 * string), in rclone's order. Remotes rclone reports from another source than
 * the configuration file ("source" other than "file", such as environment variables, which the
 * plugin never passes on) and names listing_remote_name_valid() refuses are left out. Returns 0
 * when the output is not such an array.
 */
int listing_parse_remotes(const char* json, size_t len, void (*proc)(void* ctx, const char* name, const char* type),
                          void* ctx);

/*
 * TRUE (1) for a name that can be one component of a Total Commander path: not empty, no '/' or
 * '\\' (Total Commander joins the names it is given into the next path, also into the local path
 * of a copy, so "..\\x" would leave the target folder), not only dots and spaces (Win32 strips
 * those) and valid UTF-8. Names Windows cannot store as files ("a:b", "CON") are usable here: the
 * panel shows them, and copying them is refused (config_is_plain_file_name).
 */
int listing_name_usable(const char* name, size_t len);

/*
 * TRUE (1) for a remote name the plugin passes to rclone: what rclone accepts as the name of a
 * configured remote (letters, digits, '_', '.', '+', '@', '-' and spaces, neither starting with '-'
 * or a space nor ending with a space; any non-ASCII character is left to rclone) and nothing that
 * would make "<name>:" something else - no ':' (":s3:" defines a remote on the fly, which the
 * plugin never allows), ',' (connection-string options) or path separator, and no single ASCII
 * letter (rclone on Windows reads "C:" as the drive).
 */
int listing_remote_name_valid(const char* name, size_t len);

/* What listing_version_of() finds a name to be */
#define LISTING_VERSION_NONE   0 /* Another file */
#define LISTING_VERSION_LATEST 1 /* The file itself: its latest version */
#define LISTING_VERSION_OLDER  2 /* An earlier version, *ticks its time */

/*
 * With --s3-versions or --b2-versions rclone lists the earlier versions of "report.docx" as
 * "report-v2026-12-01-143000-500.docx": "-v" and the time the version was stored (UTC, to the
 * millisecond) before the extension (lib/version of rclone 1.75.1: the extension is what follows
 * the last '.', none for a name starting with its only '.'). A crypt remote with
 * filename_encryption = off stores "report.docx.bin" and gives "report.docx-v2026-12-01-143000-500",
 * so the end of the whole name counts too. Tells whether `name` (UTF-8) is
 * `file` or one of its earlier versions, and the version's time in FILETIME ticks (UTC). A file
 * whose own name ends that way is taken for a version, as rclone takes it.
 */
int listing_version_of(const char* name, const char* file, uint64_t* ticks);

/*
 * listing_version_of() the other way round: the file `name` (UTF-8) is a version of. Writes the
 * file's name to `base` (`cap` bytes) and returns LISTING_VERSION_OLDER with the version's time in
 * *ticks, or LISTING_VERSION_LATEST with `name` itself when it has no version suffix;
 * LISTING_VERSION_NONE when `base` is too small.
 */
int listing_version_split(const char* name, char* base, size_t cap, uint64_t* ticks);

/*
 * "1234567 bytes (1.18 MiB)" (binary units, as rclone counts) into `out`; returns its length, 0
 * (and "") when `cap` is too small
 */
size_t listing_format_bytes(uint64_t bytes, char* out, size_t cap);

/*
 * The details of `rclone lsjson --stat -M [--hash]` output (one JSON object) as lines of UTF-8
 * text ("Name: ...\n", "Size: ...\n", "Metadata:\n  <key>: <value>\n"...), into `out` (`cap`
 * bytes, cut at a line's end with "(more left out)" when too small). What the remote stores
 * (names, metadata) is shown with control, bidi and invisible characters as '?' and each value cut
 * after 1 KB. Returns 0 when the output is not such an object.
 */
int listing_format_details(const char* json, size_t len, char* out, size_t cap);

/* `rclone size --json`: {"count":n,"bytes":n,"sizeless":n}; 0 when the output is not that */
int listing_parse_size(const char* json, size_t len, uint64_t* count, uint64_t* bytes, uint64_t* sizeless);

/*
 * Reads `rclone backend features` output: which remote an alias leads to. `name` gets its "Name"
 * as the configuration knows it, without the "{...}" rclone adds for options overridden in a
 * connection string (":s3" for a remote defined on the fly), and `bucket` the first component of
 * its "Root", a bucket on S3 and B2; "" for none or one of `bucket_cap` bytes or more. 0, and both
 * "", when it is not that output or the name does not fit.
 */
int listing_parse_features(const char* json, size_t len, char* name, size_t name_cap, char* bucket, size_t bucket_cap);

/*
 * 1 when the UTF-8 text `s` means only itself between double quotes on a command line, both of
 * cmd.exe and of PowerShell: no quote (PowerShell takes the typographic ones too), no variable or
 * command substitution ('%', '$', '`') and nothing that hides or fakes text (as in the details).
 * File names come from whoever stored the files, and the user pastes the command.
 */
int listing_shell_safe(const char* s);

/* `rclone about --json`: what the remote tells of its space, each LISTING_SIZE_UNKNOWN when it does not */
typedef struct {
    uint64_t total, used, trashed, other, free, objects;
} ListingAbout;

/* Reads `rclone about --json` output; 0 (and every field unknown) when it is not that */
int listing_parse_about(const char* json, size_t len, ListingAbout* out);
