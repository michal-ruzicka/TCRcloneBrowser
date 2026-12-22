/*
 * Tests of listing.c, the parser of what rclone prints: portable C, no Win32.
 */
#include <stdio.h>
#include <string.h>
#include "listing.h"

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

static void collect(void* ctx, const char* name) {
    (void)ctx;
    if (g_count < 8) snprintf(g_names[g_count], sizeof(g_names[0]), "%s", name);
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

int main(void) {
    printf("Running TCRcloneBrowser listing parser tests...\n");
    test_parse_item();
    test_stream();
    test_remotes();
    test_names();
    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    }
    printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
    return 1;
}
