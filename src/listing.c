#include "listing.h"
#include <stdio.h>
#include <string.h>
#include "json.h"
#include "timestamp.h"

/* Length of a valid UTF-8 sequence starting at s (at most `left` bytes), 0 if invalid */
static size_t utf8_sequence(const unsigned char* s, size_t left) {
    unsigned c = s[0];
    size_t n;
    unsigned min;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) n = 2, min = 0x80;
    else if (c >= 0xE0 && c <= 0xEF) n = 3, min = 0x800;
    else if (c >= 0xF0 && c <= 0xF4) n = 4, min = 0x10000;
    else return 0;
    if (n > left) return 0;
    unsigned cp = c & (0x7F >> n);
    for (size_t i = 1; i < n; ++i) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return n;
}

static int valid_utf8(const char* s, size_t len) {
    for (size_t i = 0; i < len;) {
        size_t n = utf8_sequence((const unsigned char*)s + i, len - i);
        if (n == 0) return 0;
        i += n;
    }
    return 1;
}

int listing_name_usable(const char* name, size_t len) {
    if (!name || len == 0 || len >= LISTING_NAME_BYTES || !valid_utf8(name, len)) return 0;
    int only_dots_spaces = 1;
    for (size_t i = 0; i < len; ++i) {
        if (name[i] == '/' || name[i] == '\\' || name[i] == '\0') return 0;
        if (name[i] != '.' && name[i] != ' ') only_dots_spaces = 0;
    }
    return !only_dots_spaces;
}

int listing_remote_name_valid(const char* name, size_t len) {
    if (!name || len == 0 || len >= LISTING_NAME_BYTES || !valid_utf8(name, len)) return 0;
    if (name[0] == '-' || name[0] == ' ' || name[len - 1] == ' ' || !listing_name_usable(name, len)) return 0;
    if (len == 1 && ((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z'))) {
        return 0; /* On Windows rclone takes "C:path" for the local drive C:, never a remote named C */
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c >= 0x80) continue; /* Letters and digits of other scripts: rclone decides */
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
        if (c == '_' || c == '.' || c == '+' || c == '@' || c == '-' || c == ' ') continue;
        return 0;
    }
    return 1;
}

ListingStatus listing_parse_item(const char* json, size_t len, ListingItem* out) {
    memset(out, 0, sizeof(*out));
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return LISTING_BAD_JSON;
    const JsonValue* root   = json_root(doc);
    const JsonValue* name   = json_object_get(root, "Name");
    const JsonValue* is_dir = json_object_get(root, "IsDir");
    const char* name_text   = json_string(name);
    if (!name_text || !is_dir || (is_dir->type != JSON_TRUE && is_dir->type != JSON_FALSE)) {
        json_free(doc);
        return LISTING_BAD_JSON;
    }
    size_t name_len = strlen(name_text);
    if (!listing_name_usable(name_text, name_len)) {
        json_free(doc);
        return LISTING_SKIP;
    }
    memcpy(out->name, name_text, name_len + 1);
    out->is_dir = is_dir->type == JSON_TRUE;

    unsigned long long size = 0;
    out->size = json_u64(json_object_get(root, "Size"), &size) ? (uint64_t)size : LISTING_SIZE_UNKNOWN;

    Timestamp ts;
    const char* mtime = json_string(json_object_get(root, "ModTime"));
    out->mtime = (mtime && timestamp_parse(mtime, &ts)) ? ts.utc_ticks : LISTING_TIME_UNKNOWN;
    json_free(doc);
    return LISTING_OK;
}

void listing_stream_init(ListingStream* s) {
    s->state = 0;
}

static int is_blank(const char* line, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (line[i] != ' ' && line[i] != '\t') return 0;
    }
    return 1;
}

ListingStatus listing_stream_line(ListingStream* s, const char* line, size_t len, ListingItem* out) {
    if (len > 0 && line[len - 1] == '\r') len--;
    if (is_blank(line, len)) return LISTING_SKIP;
    if (s->state == 0) {
        if (len != 1 || line[0] != '[') return LISTING_BAD_JSON;
        s->state = 1;
        return LISTING_SKIP;
    }
    if (len == 1 && line[0] == ']') { /* After "[" or the last item, never after a comma */
        if (s->state != 1 && s->state != 2) return LISTING_BAD_JSON;
        s->state = 3;
        return LISTING_SKIP;
    }
    /* An item: only where one may follow ("[" or a comma before it) */
    if ((s->state != 1 && s->state != 4) || line[0] != '{') return LISTING_BAD_JSON;
    int comma = line[len - 1] == ',';
    ListingStatus st = listing_parse_item(line, comma ? len - 1 : len, out);
    if (st == LISTING_BAD_JSON) return st;
    s->state = comma ? 4 : 2;
    return st;
}

int listing_stream_complete(const ListingStream* s) {
    return s->state == 3;
}

int listing_parse_remotes(const char* json, size_t len, void (*proc)(void* ctx, const char* name, const char* type),
                          void* ctx) {
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return 0;
    const JsonValue* root = json_root(doc);
    if (root->type != JSON_ARRAY) {
        json_free(doc);
        return 0;
    }
    for (const JsonValue* r = root->child; r; r = r->next) {
        const char* name   = json_string(json_object_get(r, "name"));
        const char* source = json_string(json_object_get(r, "source"));
        const char* type   = json_string(json_object_get(r, "type"));
        if (!name) {
            json_free(doc);
            return 0;
        }
        if (source && strcmp(source, "file") != 0) continue;
        if (!listing_remote_name_valid(name, strlen(name))) continue;
        proc(ctx, name, type ? type : "");
    }
    json_free(doc);
    return 1;
}

/* "-v2006-01-02-150405-000": rclone's version suffix (lib/version, '.' before the milliseconds made '-') */
#define VERSION_SUFFIX_LEN 23

int listing_version_of(const char* name, const char* file, uint64_t* ticks) {
    if (!name || !file || !ticks) return LISTING_VERSION_NONE;
    *ticks = 0;
    if (strcmp(name, file) == 0) return LISTING_VERSION_LATEST;
    size_t len       = strlen(name);
    const char* dot  = strrchr(name, '.');
    size_t base_len  = dot && dot != name ? (size_t)(dot - name) : len; /* ".file" is all base */
    if (base_len < VERSION_SUFFIX_LEN) return LISTING_VERSION_NONE;
    const char* v = name + base_len - VERSION_SUFFIX_LEN;
    static const char pattern[] = "-vdddd-dd-dd-dddddd-ddd";
    for (size_t i = 0; i < VERSION_SUFFIX_LEN; ++i) {
        if (pattern[i] == 'd' ? !(v[i] >= '0' && v[i] <= '9') : v[i] != pattern[i]) return LISTING_VERSION_NONE;
    }
    /* The rest must be `file`: the base before the suffix, then the extension */
    size_t head = (size_t)(v - name), file_len = strlen(file), ext_len = len - base_len;
    if (head + ext_len != file_len || memcmp(name, file, head) != 0 ||
        memcmp(name + base_len, file + head, ext_len) != 0) {
        return LISTING_VERSION_NONE;
    }
    char text[32];
    snprintf(text, sizeof(text), "%.4s-%.2s-%.2sT%.2s:%.2s:%.2s.%.3sZ", v + 2, v + 7, v + 10, v + 13, v + 15, v + 17,
             v + 20);
    Timestamp t;
    if (!timestamp_parse(text, &t) || t.second == 60) return LISTING_VERSION_NONE;
    *ticks = t.utc_ticks;
    return LISTING_VERSION_OLDER;
}
