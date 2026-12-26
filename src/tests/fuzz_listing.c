/*
 * Coverage-guided fuzz target for the parsers of rclone's output (libFuzzer entry point): the
 * line-by-line reader of `rclone lsjson`, one `lsjson --stat` object and `rclone listremotes --json`,
 * rclone's names of earlier versions, the time labels of folders and the dialog, and the details,
 * `rclone size` and `rclone about` output the properties dialog shows.
 *
 * Not part of build.cmd: it needs a compiler with libFuzzer, e.g. from src/ with clang:
 *   clang -std=c11 -g -O1 -I. -fsanitize=fuzzer,address,undefined tests/fuzz_listing.c listing.c timestamp.c json.c -o fuzz_listing
 *   ./fuzz_listing -max_len=4096 -max_total_time=3600 corpus/
 * (MSVC can build it as well with /fsanitize=fuzzer /fsanitize=address.)
 *
 * The invariants the plugin relies on are checked, so a violation aborts like a sanitizer finding.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "listing.h"
#include "timestamp.h"

#define CHECK(cond) do { if (!(cond)) abort(); } while (0)

/* An item the parser accepts has a name the plugin can show and pass back to rclone */
static void check_item(const ListingItem* item) {
    size_t len = strlen(item->name);
    CHECK(len > 0 && len < LISTING_NAME_BYTES);
    CHECK(listing_name_usable(item->name, len));
    CHECK(strchr(item->name, '/') == NULL && strchr(item->name, '\\') == NULL);
}

static void on_remote(void* ctx, const char* name, const char* type) {
    size_t* count = (size_t*)ctx;
    CHECK(type != NULL);
    CHECK(listing_remote_name_valid(name, strlen(name)));
    CHECK(name[0] != ':' && strchr(name, ':') == NULL && strchr(name, ',') == NULL);
    (*count)++;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const char* text = (const char*)data;

    /* The whole input as `rclone lsjson` output, line by line */
    ListingStream stream;
    listing_stream_init(&stream);
    ListingStatus last = LISTING_OK;
    for (size_t start = 0; start < size && last != LISTING_BAD_JSON;) {
        const char* nl = memchr(text + start, '\n', size - start);
        size_t len     = nl ? (size_t)(nl - (text + start)) : size - start;
        ListingItem item;
        last = listing_stream_line(&stream, text + start, len, &item);
        if (last == LISTING_OK) check_item(&item);
        start += len + 1;
    }
    (void)listing_stream_complete(&stream);

    /* The whole input as one `lsjson --stat` object */
    ListingItem item;
    if (listing_parse_item(text, size, &item) == LISTING_OK) check_item(&item);

    /* And as `listremotes --json` */
    size_t remotes = 0;
    (void)listing_parse_remotes(text, size, on_remote, &remotes);

    /* The input as a version's name, its first line as the file's name */
    char* copy = (char*)malloc(size + 1);
    if (!copy) return 0;
    memcpy(copy, data, size);
    copy[size]     = '\0';
    char* file     = copy;
    char* nl       = strchr(copy, '\n');
    const char* name = nl ? nl + 1 : copy;
    if (nl) *nl = '\0';
    uint64_t ticks = 1;
    int kind       = listing_version_of(name, file, &ticks);
    CHECK(kind == LISTING_VERSION_OLDER ? ticks != 0 : ticks == 0);
    if (kind == LISTING_VERSION_LATEST) CHECK(strcmp(name, file) == 0);

    /* Split, a version names a shorter file, a version of which it is */
    char base[LISTING_NAME_BYTES];
    int split = listing_version_split(name, base, sizeof(base), &ticks);
    if (split == LISTING_VERSION_LATEST) CHECK(strcmp(base, name) == 0 && ticks == 0);
    if (split == LISTING_VERSION_OLDER) {
        uint64_t again = 0;
        CHECK(ticks != 0 && strlen(base) + 23 == strlen(name));
        CHECK(listing_version_of(name, base, &again) == LISTING_VERSION_OLDER && again == ticks);
    }
    free(copy);

    /* The details: bounded, cut at a line's end, nothing hidden (controls, text-reordering marks) */
    static char details[512];
    if (listing_format_details(text, size, details, sizeof(details))) {
        size_t dlen = strlen(details);
        CHECK(dlen < sizeof(details) && (dlen == 0 || details[dlen - 1] == '\n'));
        for (size_t i = 0; i < dlen; ++i) {
            unsigned char c = (unsigned char)details[i];
            CHECK(c >= 0x20 || c == '\n');
            CHECK(c != 0x7F);
            if (i + 2 < dlen && c == 0xE2) {
                unsigned char c1 = (unsigned char)details[i + 1], c2 = (unsigned char)details[i + 2];
                CHECK(!(c1 == 0x80 && ((c2 >= 0xAA && c2 <= 0xAE) || c2 == 0x8E || c2 == 0x8F)));
                CHECK(!(c1 == 0x81 && c2 >= 0xA6 && c2 <= 0xA9));
            }
        }
    }
    uint64_t count = 0, bytes = 0, sizeless = 0;
    (void)listing_parse_size(text, size, &count, &bytes, &sizeless);
    ListingStream entries;
    listing_stream_init(&entries);
    static ListingEntry entry;
    static char latest[LISTING_PATH_BYTES];
    latest[0] = '\0';
    for (size_t start = 0, end; start < size; start = end + 1) {
        for (end = start; end < size && text[end] != '\n';) end++;
        ListingStatus st = listing_stream_entry(&entries, text + start, end - start, &entry);
        if (st == LISTING_BAD_JSON) break;
        if (st != LISTING_OK) continue;
        CHECK(strlen(entry.path) < sizeof(entry.path) && !strchr(entry.first, '/'));
        if (listing_entry_deleted(&entry, latest)) CHECK(listing_entry_earlier(&entry));
        static char folder[LISTING_NAME_BYTES];
        static ListingEntry below;
        memcpy(folder, entry.first, sizeof(folder));
        below = entry;
        CHECK(listing_entry_below(&below, folder) == (entry.nested && folder[0] != '\0'));
    }
    char remote[64], bucket[16];
    if (!listing_parse_features(text, size, remote, sizeof(remote), bucket, sizeof(bucket))) {
        CHECK(remote[0] == '\0' && bucket[0] == '\0');
    } else {
        CHECK(remote[0] != '\0' && strlen(remote) < sizeof(remote) && strlen(bucket) < sizeof(bucket));
        CHECK(!strchr(remote, '{') && !strchr(bucket, '/'));
    }
    ListingAbout about;
    if (!listing_parse_about(text, size, &about)) CHECK(about.total == LISTING_SIZE_UNKNOWN);

    /* As a label: one that parses with a zone is written and read back as the same instant */
    for (int strict = 0; strict <= 1; ++strict) {
        Timestamp t;
        if (!timestamp_parse_label(text, size, strict, &t) || !t.has_zone) continue;
        char label[64], rclone[40];
        size_t n = timestamp_format_label(t.utc_ticks, t.offset_minutes, TIMESTAMP_LABEL_FOLDER, label, sizeof(label));
        CHECK(n > 0);
        Timestamp back;
        CHECK(timestamp_parse_label(label, n, 1, &back) && back.utc_ticks == t.utc_ticks);
        CHECK(timestamp_format_rclone(t.utc_ticks, rclone, sizeof(rclone)) == 30);
    }
    return 0;
}
