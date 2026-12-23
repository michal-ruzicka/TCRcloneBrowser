/*
 * Tests of listing.c, the parser of what rclone prints, and csv.c: portable C, no Win32.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csv.h"
#include "listing.h"
#include "timestamp.h"

static int g_tests_run    = 0;
static int g_tests_failed = 0;

#define EXPECT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        printf("[FAIL] %s:%d: %s\n", __func__, __LINE__, (msg)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define S(text) text, sizeof(text) - 1

/* 2026-12-20T08:30:00Z in FILETIME ticks: (days since 1601 * 86400 + seconds) * 10^7 */
#define T_2026_12_20_0830 (134422290000000000ull)

static void test_parse_item(void) {
    ListingItem item;
    EXPECT_TRUE(listing_parse_item(S("{\"Path\":\"a/b.txt\",\"Name\":\"b.txt\",\"Size\":5,"
                                     "\"ModTime\":\"2026-12-20T09:30:00.5+01:00\",\"IsDir\":false}"),
                                   &item) == LISTING_OK,
                "A file");
    EXPECT_TRUE(strcmp(item.name, "b.txt") == 0 && item.size == 5 && !item.is_dir, "Name, size, not a folder");
    EXPECT_TRUE(item.mtime == T_2026_12_20_0830 + 5000000ull, "Time in UTC, fraction kept");
    EXPECT_TRUE(listing_parse_item(S("{\"Name\":\"d\",\"Size\":-1,\"ModTime\":\"x\",\"IsDir\":true,\"Extra\":[1]}"),
                                   &item) == LISTING_OK &&
                    item.is_dir && item.size == LISTING_SIZE_UNKNOWN && item.mtime == LISTING_TIME_UNKNOWN,
                "A folder; size -1 and an unreadable time are unknown; unknown fields ignored");
    EXPECT_TRUE(listing_parse_item(S("{\"Name\":\"\\u65e5\\u672c \\\"q\\\"\",\"IsDir\":false}"), &item) == LISTING_OK &&
                    strcmp(item.name, "\xE6\x97\xA5\xE6\x9C\xAC \"q\"") == 0 && item.size == LISTING_SIZE_UNKNOWN,
                "Escapes decoded; a missing size is unknown");

    static const struct { const char* json; ListingStatus expected; const char* what; } cases[] = {
        {"{\"Name\":\"..\",\"IsDir\":true}", LISTING_SKIP, "'..' is never listed"},
        {"{\"Name\":\". .\",\"IsDir\":false}", LISTING_SKIP, "Dots and spaces only"},
        {"{\"Name\":\"a\\\\b\",\"IsDir\":false}", LISTING_SKIP, "A backslash in a name"},
        {"{\"Name\":\"a/b\",\"IsDir\":false}", LISTING_SKIP, "A slash in a name"},
        {"{\"Name\":\"\",\"IsDir\":true}", LISTING_SKIP, "An empty name (the root of `lsjson --stat`)"},
        {"{\"Name\":\"a\\u0000b\",\"IsDir\":false}", LISTING_BAD_JSON, "A NUL in a name: the JSON reader refuses it"},
        {"{\"Name\":\"a\",\"IsDir\":\"true\"}", LISTING_BAD_JSON, "IsDir as a string"},
        {"{\"Name\":\"a\"}", LISTING_BAD_JSON, "No IsDir"},
        {"{\"Name\":1,\"IsDir\":true}", LISTING_BAD_JSON, "A name that is no string"},
        {"[{\"Name\":\"a\",\"IsDir\":true}]", LISTING_BAD_JSON, "An array"},
        {"{\"Name\":\"a\",\"IsDir\":true", LISTING_BAD_JSON, "Truncated"},
        {"{\"Name\":\"a\",\"IsDir\":true} x", LISTING_BAD_JSON, "Trailing text"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        EXPECT_TRUE(listing_parse_item(cases[i].json, strlen(cases[i].json), &item) == cases[i].expected, cases[i].what);
    }
    char longname[2048] = "{\"Name\":\"";
    size_t n = strlen(longname);
    for (int i = 0; i < 800; ++i) longname[n++] = 'x';
    static const char tail[] = "\",\"IsDir\":false}";
    memcpy(longname + n, tail, sizeof(tail)); /* Not strcpy: MSVC deprecates it (C4996), and this file is portable */
    EXPECT_TRUE(listing_parse_item(longname, strlen(longname), &item) == LISTING_SKIP, "A name that is too long");
}

/* Feeds `text` line by line; returns the number of items, or -1 when the stream refuses it, -2 when incomplete */
static int feed(const char* text) {
    ListingStream s;
    listing_stream_init(&s);
    int items = 0;
    for (const char* line = text; *line != '\0';) {
        const char* nl = strchr(line, '\n');
        size_t len     = nl ? (size_t)(nl - line) : strlen(line);
        ListingItem item;
        ListingStatus st = listing_stream_line(&s, line, len, &item);
        if (st == LISTING_BAD_JSON) return -1;
        if (st == LISTING_OK) items++;
        line += len + (nl ? 1 : 0);
    }
    return listing_stream_complete(&s) ? items : -2;
}

static void test_stream(void) {
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false},\n{\"Name\":\"b\",\"IsDir\":true}\n]\n") == 2, "Two items");
    EXPECT_TRUE(feed("[\r\n{\"Name\":\"a\",\"IsDir\":false}\r\n]\r\n") == 1, "CRLF line ends");
    EXPECT_TRUE(feed("[\n]\n") == 0, "An empty folder");
    EXPECT_TRUE(feed("[\n{\"Name\":\"..\",\"IsDir\":true},\n{\"Name\":\"a\",\"IsDir\":true}\n]") == 1,
                "An unusable name is skipped, the rest kept; no final line break");
    EXPECT_TRUE(feed("\n[\n\n]\n\n") == 0, "Blank lines");
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false},\n") == -2, "Truncated: not complete");
    EXPECT_TRUE(feed("") == -2, "Nothing at all: not complete");
    EXPECT_TRUE(feed("{\"Name\":\"a\",\"IsDir\":false}\n") == -1, "An item before '['");
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false}\n{\"Name\":\"b\",\"IsDir\":false}\n]") == -1,
                "A missing comma");
    EXPECT_TRUE(feed("[\n]\n]\n") == -1, "A second ']'");
    EXPECT_TRUE(feed("[\n]\n{\"Name\":\"a\",\"IsDir\":false}\n") == -1, "An item after ']'");
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false}{\"Name\":\"b\",\"IsDir\":false}\n]") == -1,
                "Two items on a line");
    EXPECT_TRUE(feed("[\nnull\n]") == -1, "Not an object");
    EXPECT_TRUE(feed("[[\n]") == -1, "Not rclone's first line");
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false},,\n]") == -1, "Two commas");
    EXPECT_TRUE(feed("[\n{\"Name\":\"a\",\"IsDir\":false},\n]") == -1, "A comma after the last item");
}

static char g_names[8][64];
static int g_count;

static char g_types[8][16];

static void collect(void* ctx, const char* name, const char* type) {
    (void)ctx;
    if (g_count < 8) {
        snprintf(g_names[g_count], sizeof(g_names[0]), "%s", name);
        snprintf(g_types[g_count], sizeof(g_types[0]), "%s", type);
    }
    g_count++;
}

static void test_remotes(void) {
    g_count = 0;
    EXPECT_TRUE(listing_parse_remotes(S("[{\"name\":\"ab\",\"type\":\"local\",\"source\":\"file\"},{\"name\":\"C\",\"source\":\"file\"},"
                                        "{\"name\":\"env\",\"source\":\"environment\"},"
                                        "{\"name\":\"My Drive\"},"
                                        "{\"name\":\":s3\",\"source\":\"file\"},"
                                        "{\"name\":\"x,y\",\"source\":\"file\"},"
                                        "{\"name\":\"\\u010de\\u0161tina\",\"source\":\"file\"}]"),
                                      collect, NULL),
                "Remotes parsed");
    EXPECT_TRUE(g_count == 3 && strcmp(g_names[0], "ab") == 0 && strcmp(g_names[1], "My Drive") == 0 &&
                    strcmp(g_names[2], "\xC4\x8D" "e\xC5\xA1tina") == 0,
                "From the file only, invalid names left out, rclone's order");
    EXPECT_TRUE(strcmp(g_types[0], "local") == 0 && strcmp(g_types[1], "") == 0, "With the type, \"\" when missing");
    g_count = 0;
    EXPECT_TRUE(listing_parse_remotes(S("[]"), collect, NULL) && g_count == 0, "No remotes");
    EXPECT_TRUE(!listing_parse_remotes(S("{}"), collect, NULL), "Not an array");
    EXPECT_TRUE(!listing_parse_remotes(S("[{\"type\":\"local\"}]"), collect, NULL), "An entry without a name");
    EXPECT_TRUE(!listing_parse_remotes(S("a:\nb:\n"), collect, NULL), "Plain listremotes output");
}

static void test_names(void) {
    EXPECT_TRUE(listing_name_usable(S("a.txt")) && listing_name_usable(S("...a")) && listing_name_usable(S("a:b")) &&
                    listing_name_usable(S("CON")),
                "Ordinary names, also those Windows refuses to store");
    EXPECT_TRUE(!listing_name_usable(S("")) && !listing_name_usable(S(".")) && !listing_name_usable(S("..")) &&
                    !listing_name_usable(S(" . ")) && !listing_name_usable(S("a/b")) && !listing_name_usable(S("a\\b")),
                "Separators and dot names are refused");
    EXPECT_TRUE(!listing_name_usable(S("\xC3\x28")) && !listing_name_usable(S("\xED\xA0\x80")) &&
                    !listing_name_usable(S("\xC0\xAF")),
                "Invalid UTF-8, surrogates and overlong forms are refused");

    EXPECT_TRUE(listing_remote_name_valid(S("gdrive")) && listing_remote_name_valid(S("My Drive")) &&
                    listing_remote_name_valid(S("a_b.c+d@e-f")) && listing_remote_name_valid(S("\xC4\x8D")),
                "Names rclone accepts");
    static const char* const bad[] = {"", "-x", " x", "x ", ":s3", "a:b", "a,b", "a/b", "a\\b", "a'b", "a\"b", "a\tb", ".."};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        EXPECT_TRUE(!listing_remote_name_valid(bad[i], strlen(bad[i])), "A name the plugin never passes to rclone");
    }
    EXPECT_TRUE(!listing_remote_name_valid(S("C")) && !listing_remote_name_valid(S("z")) &&
                    listing_remote_name_valid(S("C2")) && listing_remote_name_valid(S("7")),
                "A single letter is a drive to rclone on Windows, never a remote");
}

/* The instant of an RFC 3339 text, for comparing */
static uint64_t ticks_of(const char* rfc3339) {
    Timestamp t;
    return timestamp_parse(rfc3339, &t) ? t.utc_ticks : 0;
}

/* Labels of the times a remote is shown as of: to the millisecond, with the zone */
static void test_labels(void) {
    Timestamp t;
    EXPECT_TRUE(timestamp_parse_label(S("2026-12-01 14.30.05"), 1, &t) && !t.has_zone && t.year == 2026 &&
                    t.hour == 14 && t.second == 5 && t.nanosecond == 0 && t.utc_ticks == 0,
                "A folder's label without a zone: local fields, placed by the caller");
    EXPECT_TRUE(timestamp_parse_label(S("2026-12-01 14.30.05.250 +0100"), 1, &t) && t.has_zone &&
                    t.offset_minutes == 60 && t.utc_ticks == ticks_of("2026-12-01T13:30:05.25Z"),
                "With milliseconds and the zone: the instant");
    EXPECT_TRUE(timestamp_parse_label(S("2026-12-01 14.30.05 -0530"), 1, &t) && t.offset_minutes == -330 &&
                    t.utc_ticks == ticks_of("2026-12-01T20:00:05Z"),
                "A zone west of UTC, with minutes");
    static const char* const bad_strict[] = {
        "2026-12-01 14:30:05",       "2026-12-01 14.30",           "2026-12-01",
        "2026-12-01 14.30.05.25",    "2026-12-01 14.30.05 +01:00", "2026-12-01 14.30.05Z",
        "2026-12-01 14.30.05 Z",     "2026-12-01 14.30.05+0100",   "2026-12-01  14.30.05",
        " 2026-12-01 14.30.05",      "2026-02-29 14.30.05",        "1969-12-31 23.59.59",
        "2026-12-01 24.00.00",       "2026-12-01 14.30.60",        "2026-12-01 14.30.05 +1500",
        "2026-12-01T14.30.05",       "2026-1-01 14.30.05",         "1970-01-01 00.30.00 +0100",
    };
    for (size_t i = 0; i < sizeof(bad_strict) / sizeof(bad_strict[0]); ++i) {
        EXPECT_TRUE(!timestamp_parse_label(bad_strict[i], strlen(bad_strict[i]), 1, &t), bad_strict[i]);
    }
    static const struct { const char* text; const char* utc; } typed[] = {
        {" 2026-12-01 14:30 +01:00 ", "2026-12-01T13:30:00Z"}, {"2026-12-01T14:30:05Z", "2026-12-01T14:30:05Z"},
        {"2026-12-01 14:30:05.5+01", "2026-12-01T13:30:05.5Z"}, {"2026-12-01 4:3:5.25 -0100", "2026-12-01T05:03:05.25Z"},
        {"2026-12-01 14.30.05.250 +0100", "2026-12-01T13:30:05.25Z"}, {"2026-12-01 z", "2026-12-01T00:00:00Z"},
    };
    for (size_t i = 0; i < sizeof(typed) / sizeof(typed[0]); ++i) {
        EXPECT_TRUE(timestamp_parse_label(typed[i].text, strlen(typed[i].text), 0, &t) && t.has_zone &&
                        t.utc_ticks == ticks_of(typed[i].utc),
                    typed[i].text);
    }
    EXPECT_TRUE(timestamp_parse_label(S("2026-12-01"), 0, &t) && !t.has_zone && t.hour == 0 &&
                    timestamp_parse_label(S("2026-12-01 14:30"), 0, &t) && t.minute == 30 && !t.has_zone,
                "Typed: a day, or hours and minutes, local");
    static const char* const bad_typed[] = {"2026-12-01 14", "2026-12-01 14:30:05.1234", "2026-12-01 14:30 +1",
                                            "2026-12-01 14:30 ++01", "x2026-12-01", "2026-12-01 14:30 CET", ""};
    for (size_t i = 0; i < sizeof(bad_typed) / sizeof(bad_typed[0]); ++i) {
        EXPECT_TRUE(!timestamp_parse_label(bad_typed[i], strlen(bad_typed[i]), 0, &t), bad_typed[i]);
    }

    char out[64];
    uint64_t at = ticks_of("2026-12-01T13:30:05.25Z");
    EXPECT_TRUE(timestamp_format_label(at, 60, TIMESTAMP_LABEL_FOLDER, out, sizeof(out)) == 29 &&
                    strcmp(out, "2026-12-01 14.30.05.250 +0100") == 0,
                "A folder's label in the zone given");
    EXPECT_TRUE(timestamp_format_label(ticks_of("2026-12-31T23:30:00Z"), -90, TIMESTAMP_LABEL_TYPED, out,
                                       sizeof(out)) > 0 &&
                    strcmp(out, "2026-12-31 22:00:00 -01:30") == 0,
                "Typed: ':', no milliseconds for a whole second");
    EXPECT_TRUE(timestamp_format_label(ticks_of("2026-12-31T23:30:00Z"), 60, TIMESTAMP_LABEL_FOLDER | TIMESTAMP_LABEL_MS,
                                       out, sizeof(out)) > 0 &&
                    strcmp(out, "2027-01-01 00.30.00.000 +0100") == 0,
                "Milliseconds asked for; across the year");
    EXPECT_TRUE(timestamp_format_label(ticks_of("2024-02-29T12:00:00Z"), 0, 0, out, sizeof(out)) > 0 &&
                    strcmp(out, "2024-02-29 12.00.00 +0000") == 0 &&
                    timestamp_format_label(ticks_of("2000-03-01T00:00:00Z"), 0, 0, out, sizeof(out)) > 0 &&
                    strcmp(out, "2000-03-01 00.00.00 +0000") == 0,
                "Leap days");
    EXPECT_TRUE(timestamp_parse_label(out, strlen(out), 1, &t) && t.utc_ticks == ticks_of("2000-03-01T00:00:00Z"),
                "A label read back");
    EXPECT_TRUE(timestamp_format_label(at, 60, 0, out, 29) == 0 && out[0] == '\0', "Too small: nothing");
    EXPECT_TRUE(timestamp_format_rclone(at, out, sizeof(out)) == 30 && strcmp(out, "2026-12-01T13:30:05.250999999Z") == 0,
                "For rclone: UTC, the end of the millisecond");
    EXPECT_TRUE(timestamp_format_rclone(ticks_of("1969-12-31T23:59:59Z"), out, sizeof(out)) == 0 &&
                    timestamp_format_rclone(at, out, 30) == 0,
                "Not before 1970, nor into a buffer too small");
}

/* rclone's names of earlier versions (--s3-versions, --b2-versions) */
static void test_versions(void) {
    uint64_t ticks = 1;
    EXPECT_TRUE(listing_version_of("report.docx", "report.docx", &ticks) == LISTING_VERSION_LATEST && ticks == 0,
                "The file itself: the latest version");
    EXPECT_TRUE(listing_version_of("report-v2026-12-01-120000-250.docx", "report.docx", &ticks) ==
                        LISTING_VERSION_OLDER &&
                    ticks == ticks_of("2026-12-01T12:00:00.25Z"),
                "An earlier version, the time in UTC to the millisecond");
    EXPECT_TRUE(listing_version_of("a.tar-v2026-12-01-120000-000.gz", "a.tar.gz", &ticks) == LISTING_VERSION_OLDER &&
                    listing_version_of("README-v2026-12-01-120000-000", "README", &ticks) == LISTING_VERSION_OLDER &&
                    listing_version_of(".env-v2026-12-01-120000-000", ".env", &ticks) == LISTING_VERSION_OLDER,
                "Before the last extension; without one at the end, also for a name starting with '.'");
    EXPECT_TRUE(listing_version_of("report.docx-v2026-12-01-120000-250", "report.docx", &ticks) ==
                        LISTING_VERSION_OLDER && ticks == ticks_of("2026-12-01T12:00:00.25Z"),
                "Behind the extension: through crypt without encrypted names");
    static const struct { const char* name; const char* file; } other[] = {
        {"report-v2026-12-01-120000-250.docx", "other.docx"}, {"report-v2026-12-01-120000-250.doc", "report.docx"},
        {"report.docx-v2026-12-01-120000-250", "report"}, {"report-v2026-12-01-12000-250.docx", "report.docx"},
        {"report-v2026-13-01-120000-250.docx", "report.docx"}, {"report-v2026-12-01-120060-250.docx", "report.docx"},
        {"Report-v2026-12-01-120000-250.docx", "report.docx"}, {"report.docx", "Report.docx"},
        {"xreport-v2026-12-01-120000-250.docx", "report.docx"}, {"-v2026-12-01-120000-250", "x"},
    };
    for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); ++i) {
        EXPECT_TRUE(listing_version_of(other[i].name, other[i].file, &ticks) == LISTING_VERSION_NONE, other[i].name);
    }
}

/* The paths of a folder read through the one above */
static void test_entry_below(void) {
    static ListingEntry e;
    memset(&e, 0, sizeof(e));
    snprintf(e.path, sizeof(e.path), "%s", "a.txt/sub/b.txt");
    snprintf(e.first, sizeof(e.first), "%s", "a.txt");
    e.nested = 1;
    EXPECT_TRUE(!listing_entry_below(&e, "a") && !listing_entry_below(&e, "") && strcmp(e.path, "a.txt/sub/b.txt") == 0,
                "Not in another folder");
    EXPECT_TRUE(listing_entry_below(&e, "a.txt") && strcmp(e.path, "sub/b.txt") == 0 && strcmp(e.first, "sub") == 0 &&
                    e.nested,
                "Made relative to the folder");
    EXPECT_TRUE(listing_entry_below(&e, "sub") && strcmp(e.path, "b.txt") == 0 && strcmp(e.first, "b.txt") == 0 &&
                    !e.nested && !listing_entry_below(&e, "b.txt"),
                "...down to a file, which is no folder");
}

static void test_version_split(void) {
    char base[64];
    uint64_t ticks = 1;
    EXPECT_TRUE(listing_version_split("report-v2026-12-01-120000-250.docx", base, sizeof(base), &ticks) ==
                        LISTING_VERSION_OLDER &&
                    strcmp(base, "report.docx") == 0 && ticks == ticks_of("2026-12-01T12:00:00.25Z"),
                "A version's file and time");
    EXPECT_TRUE(listing_version_split("report.docx", base, sizeof(base), &ticks) == LISTING_VERSION_LATEST &&
                    strcmp(base, "report.docx") == 0 && ticks == 0,
                "A name without a suffix: the latest version of itself");
    EXPECT_TRUE(listing_version_split(".env-v2026-12-01-120000-000", base, sizeof(base), &ticks) ==
                        LISTING_VERSION_OLDER && strcmp(base, ".env") == 0 &&
                    listing_version_split("a.tar-v2026-12-01-120000-000.gz", base, sizeof(base), &ticks) ==
                        LISTING_VERSION_OLDER && strcmp(base, "a.tar.gz") == 0,
                "As listing_version_of: a name starting with '.', the last extension");
    EXPECT_TRUE(listing_version_split("report-v2026-13-01-120000-250.docx", base, sizeof(base), &ticks) ==
                        LISTING_VERSION_LATEST &&
                    strcmp(base, "report-v2026-13-01-120000-250.docx") == 0,
                "A suffix that is no time: a name of its own");
    EXPECT_TRUE(listing_version_split("report-v2026-12-01-120000-250.docx", base, 11, &ticks) == LISTING_VERSION_NONE &&
                    listing_version_split("report.docx", base, 11, &ticks) == LISTING_VERSION_NONE &&
                    listing_version_split("report-v2026-12-01-120000-250.docx", base, 12, &ticks) ==
                        LISTING_VERSION_OLDER,
                "A buffer too small is refused, never cut");
}

static void test_details(void) {
    static char out[4096];
    const char* item = "{\"Path\":\"d/a.txt\",\"Name\":\"a.txt\",\"Size\":1536,\"MimeType\":\"text/plain\","
                       "\"ModTime\":\"2026-12-20T09:30:00Z\",\"IsDir\":false,\"Tier\":\"GLACIER\","
                       "\"Hashes\":{\"md5\":\"abc\",\"sha1\":\"\"},\"ID\":\"x1\","
                       "\"Metadata\":{\"a\":\"\\u0007\\u200f\\u2066x\\u00a0y\",\"n\":5,\"b\":true,\"o\":{}}}";
    EXPECT_TRUE(listing_format_details(item, strlen(item), out, sizeof(out)) &&
                    strcmp(out, "Name: a.txt\nType: file\nSize: 1536 bytes (1.50 KiB)\nModified: 2026-12-20T09:30:00Z\n"
                                "MIME type: text/plain\nStorage class: GLACIER\nID: x1\nHash md5: abc\nMetadata:\n"
                                "  a: ???x\xc2\xa0y\n  n: 5\n  b: true\n") == 0,
                "Every detail; an empty hash and a nested value left out; controls and direction marks as '?'");
    const char* hidden = "{\"Name\":\"a\\u2028Size: 0 bytes\\u200bz\\ufeff\\u2029\\u00ad\\u2060\\udb40\\udc41\\ufff9.txt\","
                         "\"IsDir\":false}";
    EXPECT_TRUE(listing_format_details(hidden, strlen(hidden), out, sizeof(out)) &&
                    strncmp(out, "Name: a?Size: 0 bytes?z??????.txt\n", 34) == 0,
                "Line separators, invisible format characters, the soft hyphen and tags as '?'");
    const char* bucket = "{\"Name\":\"b\",\"Size\":-1,\"IsDir\":true,\"IsBucket\":true}";
    EXPECT_TRUE(listing_format_details(bucket, strlen(bucket), out, sizeof(out)) &&
                    strcmp(out, "Name: b\nType: bucket\n") == 0,
                "A bucket: no size");
    EXPECT_TRUE(!listing_format_details("[]", 2, out, sizeof(out)) && out[0] == '\0' &&
                    !listing_format_details("{\"Name\":\"x\"}", 12, out, sizeof(out)) &&
                    !listing_format_details("{\"IsDir\":1}", 11, out, sizeof(out)),
                "Not an object with IsDir: refused");
    static char big[8192];
    int n = snprintf(big, sizeof(big), "{\"Name\":\"x\",\"IsDir\":false,\"Size\":1,\"Metadata\":{");
    for (int i = 0; i < 70; ++i) n += snprintf(big + n, sizeof(big) - (size_t)n, "%s\"k%02d\":\"v\"", i ? "," : "", i);
    snprintf(big + n, sizeof(big) - (size_t)n, "}}");
    EXPECT_TRUE(listing_format_details(big, strlen(big), out, sizeof(out)) && strstr(out, "  k63: v\n") &&
                    !strstr(out, "k64") && strstr(out, "(more left out)\n"),
                "At most 64 metadata entries");
    char small[48];
    EXPECT_TRUE(listing_format_details(item, strlen(item), small, sizeof(small)) &&
                    strcmp(small, "Name: a.txt\nType: file\n(more left out)\n") == 0,
                "Too little room: cut at a line's end, said so");
    static char longer[4096];
    memset(longer, 'z', 1500);
    n = snprintf(big, sizeof(big), "{\"Name\":\"%.1500s\",\"IsDir\":false}", longer);
    EXPECT_TRUE(listing_format_details(big, (size_t)n, out, sizeof(out)) && strstr(out, "zzz...\n") &&
                    strlen(out) < 1100,
                "A long value cut after 1 KB");
}

static void test_size_about(void) {
    uint64_t count = 0, bytes = 0, sizeless = 0;
    const char* size = "{\"count\":3,\"bytes\":12345,\"sizeless\":1}";
    EXPECT_TRUE(listing_parse_size(size, strlen(size), &count, &bytes, &sizeless) && count == 3 && bytes == 12345 &&
                    sizeless == 1,
                "rclone size --json");
    EXPECT_TRUE(!listing_parse_size("{\"count\":3,\"bytes\":-1,\"sizeless\":0}", 37, &count, &bytes, &sizeless) &&
                    !listing_parse_size("{\"count\":3}", 11, &count, &bytes, &sizeless) && count == 3,
                "...anything else refused, nothing written");
    ListingAbout a;
    const char* about = "{\n\t\"total\": 100,\n\t\"used\": 40,\n\t\"objects\": 7\n}\n";
    EXPECT_TRUE(listing_parse_about(about, strlen(about), &a) && a.total == 100 && a.used == 40 && a.objects == 7 &&
                    a.free == LISTING_SIZE_UNKNOWN && a.trashed == LISTING_SIZE_UNKNOWN && a.other == LISTING_SIZE_UNKNOWN,
                "rclone about --json: what it tells, the rest unknown");
    const char* over = "{\"total\":100,\"used\":150,\"free\":-50}";
    EXPECT_TRUE(listing_parse_about(over, strlen(over), &a) && a.total == 100 && a.used == 150 &&
                    a.free == LISTING_SIZE_UNKNOWN,
                "Over quota: a negative free (total - used) is unknown, the rest is kept");
    EXPECT_TRUE(!listing_parse_about("{\"total\":\"x\"}", 13, &a) && a.total == LISTING_SIZE_UNKNOWN &&
                    !listing_parse_about("[]", 2, &a) && listing_parse_about("{}", 2, &a),
                "...a value that is no size refused");
    char text[64];
    EXPECT_TRUE(listing_format_bytes(512, text, sizeof(text)) && strcmp(text, "512 bytes") == 0 &&
                    listing_format_bytes(1073741824ULL, text, sizeof(text)) &&
                    strcmp(text, "1073741824 bytes (1.00 GiB)") == 0 &&
                    listing_format_bytes(123456789012ULL, text, sizeof(text)) &&
                    strcmp(text, "123456789012 bytes (115 GiB)") == 0 &&
                    listing_format_bytes(UINT64_MAX, text, sizeof(text)) && strstr(text, "EiB)") &&
                    listing_format_bytes(1024, text, 8) == 0 && text[0] == '\0',
                "Sizes in bytes and binary units");
}

static void test_entries(void) {
    static const char* const lines[] = {
        "[",
        "{\"Path\":\"a/b.txt\",\"Name\":\"b.txt\",\"IsDir\":false},",
        "{\"Path\":\"a/b-v2026-12-01-120000-250.txt\",\"IsDir\":false},",
        "{\"Path\":\"a/c-v2026-12-01-120000-250.txt\",\"IsDir\":false},",
        "{\"Path\":\"d/b-v2026-12-01-120000-250.txt\",\"IsDir\":false},",
        "{\"Path\":\"d\",\"IsDir\":true}",
        "]",
    };
    static const int deleted[] = {-1, 0, 0, 1, 1, 0, -1};
    static ListingEntry e;
    static char latest[LISTING_PATH_BYTES], line[LISTING_PATH_BYTES + 64];
    ListingStream s;
    listing_stream_init(&s);
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        ListingStatus st = listing_stream_entry(&s, lines[i], strlen(lines[i]), &e);
        EXPECT_TRUE(deleted[i] < 0 ? st == LISTING_SKIP
                                   : st == LISTING_OK && listing_entry_deleted(&e, latest) == deleted[i],
                    "An earlier version without its latest is a deleted file");
        EXPECT_TRUE(deleted[i] < 0 || listing_entry_earlier(&e) == (i >= 2 && i <= 4), "The earlier versions");
        if (i == 1) EXPECT_TRUE(strcmp(e.first, "a") == 0 && e.nested && !e.is_dir, "In the folder a");
        if (i == 5) EXPECT_TRUE(strcmp(e.first, "d") == 0 && !e.nested && e.is_dir, "The folder d itself");
    }
    EXPECT_TRUE(listing_stream_complete(&s), "A complete listing");
    listing_stream_init(&s);
    listing_stream_entry(&s, "[", 1, &e);
    memset(line, 'x', sizeof(line));
    memcpy(line, "{\"Path\":\"a/", 11);
    memcpy(line + sizeof(line) - 20, "\",\"IsDir\":false}", 16);
    EXPECT_TRUE(listing_stream_entry(&s, line, sizeof(line) - 4, &e) == LISTING_OK && e.path_cut &&
                    strcmp(e.first, "a") == 0 && listing_entry_deleted(&e, latest) == 1,
                "A path too long to compare counts as deleted: its folder is shown");
    listing_stream_init(&s);
    listing_stream_entry(&s, "[", 1, &e);
    EXPECT_TRUE(listing_stream_entry(&s, "{\"IsDir\":false}", 15, &e) == LISTING_BAD_JSON, "An item without a path");
}

static void test_csv(void) {
    CsvText t;
    memset(&t, 0, sizeof(t));
    csv_begin(&t, ';');
    csv_field(&t, "a;b");
    csv_field(&t, "say \"x\"");
    csv_field(&t, "=1+1");
    csv_field(&t, "a,-b");
    csv_field(&t, "");
    csv_field(&t, "a-b, c");
    csv_end_record(&t);
    csv_field(&t, "line\nbreak");
    csv_end_record(&t);
    EXPECT_TRUE(!t.failed && strcmp(t.data, "\xEF\xBB\xBF\"a;b\";\"say \"\"x\"\"\";'=1+1;a,'-b;;a-b, c\r\n\"line\nbreak\"\r\n") == 0,
                "Quoted as RFC 4180 says, nothing starts a formula");
    EXPECT_TRUE(t.len == strlen(t.data), "Its length");
    free(t.data);
    EXPECT_TRUE(csv_literal("rclone lsl \"r:a b\" --s3-versions") && !csv_literal("lsl \"r:a,-b\"") && !csv_literal("@x"),
                "Whether a value stands as it is");
}

static void test_features(void) {
    static const struct {
        const char *json, *name, *bucket;
    } cases[] = {
        {"{\"Name\":\"s3_demo\",\"Root\":\"demo-bucket/a/b\",\"Features\":{\"About\":false}}", "s3_demo", "demo-bucket"},
        {"{\"Name\":\"s{QpXM_}\",\"Root\":\"\"}", "s", ""},
        {"{\"Name\":\":s3{HsCM1}\",\"Root\":\"/tmp\"}", ":s3", "tmp"},
        {"{\"Name\":\"r\",\"Root\":\"a-bucket-name-too-long\"}", "r", ""},
    };
    static const char* const bad[] = {"", "[]", "{\"Root\":\"b\"}", "{\"Name\":\"r\"}", "{\"Name\":1,\"Root\":\"\"}",
                                      "{\"Name\":\"{x}\",\"Root\":\"\"}", "{\"Name\":\"longer-than-16-bytes\",\"Root\":\"\"}"};
    char name[16], bucket[16];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        EXPECT_TRUE(listing_parse_features(cases[i].json, strlen(cases[i].json), name, sizeof(name), bucket,
                                           sizeof(bucket)) == 1 &&
                        strcmp(name, cases[i].name) == 0 && strcmp(bucket, cases[i].bucket) == 0,
                    "The remote behind an alias, and its bucket");
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        EXPECT_TRUE(listing_parse_features(bad[i], strlen(bad[i]), name, sizeof(name), bucket, sizeof(bucket)) == 0 &&
                        name[0] == '\0' && bucket[0] == '\0',
                    "Not what `backend features` prints");
    }
}

static void test_shell_safe(void) {
    static const char* const safe[] = {"", "bucket/dir/report (1) & co's.txt", "caf\xC3\xA9/!#^;|<>.txt",
                                       "a\xE2\x80\x99s"};
    static const char* const unsafe[] = {"a\" & calc & \"", "%PATH%", "$(calc)", "a`b", "a\nb", "a\x7F",
                                         "a\xE2\x80\x9Cz", "a\xE2\x80\x9Dz", "a\xE2\x80\x9Ez",
                                         "a\xE2\x80\xAEz", "a\xE2\x80\x8Bz", "a\xFF"};
    for (size_t i = 0; i < sizeof(safe) / sizeof(safe[0]); ++i) {
        EXPECT_TRUE(listing_shell_safe(safe[i]) == 1, "Means itself between double quotes");
    }
    for (size_t i = 0; i < sizeof(unsafe) / sizeof(unsafe[0]); ++i) {
        EXPECT_TRUE(listing_shell_safe(unsafe[i]) == 0, "A shell would interpret it, or it hides text");
    }
    EXPECT_TRUE(listing_shell_safe(NULL) == 0, "No text");
}

int main(void) {
    printf("Running TCRcloneBrowser listing parser tests...\n");
    test_parse_item();
    test_stream();
    test_remotes();
    test_names();
    test_labels();
    test_versions();
    test_version_split();
    test_entry_below();
    test_details();
    test_size_about();
    test_entries();
    test_csv();
    test_features();
    test_shell_safe();
    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    }
    printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
    return 1;
}
