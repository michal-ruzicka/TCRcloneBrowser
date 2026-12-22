/*
 * Coverage-guided fuzz target for the parsers of rclone's output (libFuzzer entry point): the
 * line-by-line reader of `rclone lsjson`, one `lsjson --stat` object and `rclone listremotes --json`,
 * rclone's names of earlier versions, and the time labels of folders and the dialog.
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
    free(copy);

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
