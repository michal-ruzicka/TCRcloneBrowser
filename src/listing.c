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
    const char* path = json_string(json_object_get(root, "Path"));
    out->nested      = path && strchr(path, '/') != NULL;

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

static ListingStatus parse_entry(const char* json, size_t len, ListingEntry* out) {
    memset(out, 0, sizeof(*out));
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return LISTING_BAD_JSON;
    const JsonValue* root   = json_root(doc);
    const JsonValue* is_dir = json_object_get(root, "IsDir");
    const char* path        = json_string(json_object_get(root, "Path"));
    int ok = path && is_dir && (is_dir->type == JSON_TRUE || is_dir->type == JSON_FALSE);
    if (ok) {
        size_t path_len = strlen(path), first_len = strcspn(path, "/");
        out->is_dir   = is_dir->type == JSON_TRUE;
        out->nested   = path[first_len] == '/';
        out->path_cut = path_len >= sizeof(out->path);
        if (out->path_cut) path_len = sizeof(out->path) - 1;
        memcpy(out->path, path, path_len);
        if (first_len < sizeof(out->first)) memcpy(out->first, path, first_len);
    }
    json_free(doc);
    return ok ? LISTING_OK : LISTING_BAD_JSON;
}

/* Fills `item`, or without it `entry` */
static ListingStatus stream_line(ListingStream* s, const char* line, size_t len, ListingItem* item,
                                 ListingEntry* entry) {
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
    size_t json_len  = comma ? len - 1 : len;
    ListingStatus st = item ? listing_parse_item(line, json_len, item) : parse_entry(line, json_len, entry);
    if (st == LISTING_BAD_JSON) return st;
    s->state = comma ? 4 : 2;
    return st;
}

ListingStatus listing_stream_line(ListingStream* s, const char* line, size_t len, ListingItem* out) {
    return stream_line(s, line, len, out, NULL);
}

ListingStatus listing_stream_entry(ListingStream* s, const char* line, size_t len, ListingEntry* out) {
    return stream_line(s, line, len, NULL, out);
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

/* The suffix at the end of the first `len` bytes of `name`, or NULL */
static const char* version_suffix(const char* name, size_t len) {
    static const char pattern[] = "-vdddd-dd-dd-dddddd-ddd";
    if (len < VERSION_SUFFIX_LEN) return NULL;
    const char* v = name + len - VERSION_SUFFIX_LEN;
    for (size_t i = 0; i < VERSION_SUFFIX_LEN; ++i) {
        if (pattern[i] == 'd' ? !(v[i] >= '0' && v[i] <= '9') : v[i] != pattern[i]) return NULL;
    }
    return v;
}

int listing_version_split(const char* name, char* base, size_t cap, uint64_t* ticks) {
    if (!name || !base || cap == 0 || !ticks) return LISTING_VERSION_NONE;
    *ticks          = 0;
    size_t len      = strlen(name);
    const char* dot = strrchr(name, '.');
    size_t base_len = dot && dot != name ? (size_t)(dot - name) : len; /* ".file" is all base */
    const char* v   = version_suffix(name, base_len);
    if (!v && base_len < len) { /* Behind the extension: crypt took away the one after it (".bin") */
        v = version_suffix(name, len);
        if (v) base_len = len;
    }
    Timestamp t = {0}; /* MSVC does not see that a NULL `v` returns first (C4701) */
    if (v) {
        char text[32];
        snprintf(text, sizeof(text), "%.4s-%.2s-%.2sT%.2s:%.2s:%.2s.%.3sZ", v + 2, v + 7, v + 10, v + 13, v + 15,
                 v + 17, v + 20);
        if (!timestamp_parse(text, &t) || t.second == 60) v = NULL;
    }
    if (!v) { /* The name of a latest version */
        if (len >= cap) return LISTING_VERSION_NONE;
        memcpy(base, name, len + 1);
        return LISTING_VERSION_LATEST;
    }
    /* The base before the suffix, then the extension */
    size_t head = (size_t)(v - name), ext_len = len - base_len;
    if (head + ext_len >= cap) return LISTING_VERSION_NONE;
    memcpy(base, name, head);
    memcpy(base + head, name + base_len, ext_len);
    base[head + ext_len] = '\0';
    *ticks               = t.utc_ticks;
    return LISTING_VERSION_OLDER;
}

int listing_entry_below(ListingEntry* e, const char* folder) {
    size_t len = strlen(folder);
    if (!e->nested || len == 0 || strcmp(e->first, folder) != 0) return 0;
    size_t rest = strlen(e->path) - len; /* With the '/' and the terminator */
    memmove(e->path, e->path + len + 1, rest);
    size_t first_len = strcspn(e->path, "/");
    e->nested        = e->path[first_len] == '/';
    e->first[0]      = '\0';
    if (first_len < sizeof(e->first)) {
        memcpy(e->first, e->path, first_len);
        e->first[first_len] = '\0';
    }
    return 1;
}

int listing_entry_deleted(const ListingEntry* e, char* latest) {
    if (e->is_dir) return 0;
    if (e->path_cut) return 1; /* Not known: better a folder too many */
    const char* slash = strrchr(e->path, '/');
    size_t dir_len    = slash ? (size_t)(slash + 1 - e->path) : 0;
    char base[LISTING_PATH_BYTES];
    uint64_t ticks = 0;
    memcpy(base, e->path, dir_len);
    base[dir_len] = '\0'; /* The name follows; /analyze does not see that (C6054) */
    if (listing_version_split(e->path + dir_len, base + dir_len, sizeof(base) - dir_len, &ticks) ==
        LISTING_VERSION_OLDER) {
        base[sizeof(base) - 1] = '\0';
        return strcmp(base, latest) != 0;
    }
    memcpy(latest, e->path, strlen(e->path) + 1);
    return 0;
}

int listing_entry_earlier(const ListingEntry* e) {
    if (e->is_dir) return 0;
    if (e->path_cut) return 1; /* Not known: better a folder too many */
    const char* slash = strrchr(e->path, '/');
    char base[LISTING_PATH_BYTES];
    uint64_t ticks = 0;
    return listing_version_split(slash ? slash + 1 : e->path, base, sizeof(base), &ticks) == LISTING_VERSION_OLDER;
}

int listing_version_of(const char* name, const char* file, uint64_t* ticks) {
    if (!name || !file || !ticks) return LISTING_VERSION_NONE;
    *ticks = 0;
    if (strcmp(name, file) == 0) return LISTING_VERSION_LATEST;
    char base[LISTING_NAME_BYTES];
    if (listing_version_split(name, base, sizeof(base), ticks) == LISTING_VERSION_OLDER && strcmp(base, file) == 0) {
        return LISTING_VERSION_OLDER;
    }
    *ticks = 0;
    return LISTING_VERSION_NONE;
}

/* Appends to a bounded text; once full, nothing more is added (Text.full) */
typedef struct {
    char* out;
    size_t cap, len;
    int full;
} Text;

static void text_add(Text* t, const char* s, size_t n) {
    if (t->full) return;
    if (t->len + n + 1 > t->cap) {
        t->full = 1;
        return;
    }
    memcpy(t->out + t->len, s, n);
    t->len += n;
    t->out[t->len] = '\0';
}

static void text_str(Text* t, const char* s) {
    text_add(t, s, strlen(s));
}

/*
 * A value written by whoever stored the object, made safe to show: characters that can hide or
 * fake text (hides_text) and bytes that are not UTF-8 become '?', and it is cut after
 * LISTING_DETAIL_VALUE_BYTES bytes at a character's start
 */
#define LISTING_DETAIL_VALUE_BYTES 1024

/*
 * TRUE for a character that can hide or fake text in the details: controls, line and paragraph
 * separators, bidi marks, embeddings, overrides and isolates, zero-width and other invisible
 * format characters, the soft hyphen, interlinear annotations and tags. `c` is one valid UTF-8
 * sequence of `n` bytes.
 */
static int hides_text(const unsigned char* c, size_t n) {
    uint32_t cp = n == 1   ? c[0]
                  : n == 2 ? ((uint32_t)(c[0] & 0x1F) << 6) | (c[1] & 0x3F)
                  : n == 3 ? ((uint32_t)(c[0] & 0x0F) << 12) | ((uint32_t)(c[1] & 0x3F) << 6) | (c[2] & 0x3F)
                           : ((uint32_t)(c[0] & 0x07) << 18) | ((uint32_t)(c[1] & 0x3F) << 12) |
                                 ((uint32_t)(c[2] & 0x3F) << 6) | (c[3] & 0x3F);
    return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0xAD || cp == 0x61C || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF ||
           (cp >= 0xFFF9 && cp <= 0xFFFB) || (cp >= 0xE0000 && cp <= 0xE007F);
}

int listing_shell_safe(const char* s) {
    if (!s) return 0;
    size_t len = strlen(s);
    for (size_t i = 0; i < len;) {
        const unsigned char* c = (const unsigned char*)s + i;
        size_t n = utf8_sequence(c, len - i);
        if (n == 0 || hides_text(c, n)) return 0;
        if (n == 1 && (c[0] == '"' || c[0] == '%' || c[0] == '$' || c[0] == '`')) return 0;
        if (n == 3 && c[0] == 0xE2 && c[1] == 0x80 && c[2] >= 0x9C && c[2] <= 0x9E) return 0; /* U+201C to U+201E */
        i += n;
    }
    return 1;
}

static void text_value(Text* t, const char* s) {
    size_t len = strlen(s), shown = 0;
    for (size_t i = 0; i < len;) {
        const unsigned char* c = (const unsigned char*)s + i;
        size_t n = utf8_sequence(c, len - i);
        int invalid = n == 0;
        if (invalid) n = 1; /* Not UTF-8: shown as '?' */
        if (shown + n > LISTING_DETAIL_VALUE_BYTES) {
            text_str(t, "...");
            return;
        }
        if (invalid || hides_text(c, n)) {
            text_add(t, "?", 1);
        } else {
            text_add(t, (const char*)c, n);
        }
        shown += n;
        i += n;
    }
}

size_t listing_format_bytes(uint64_t bytes, char* out, size_t cap) {
    static const char* const units[] = {"KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    if (!out || cap == 0) return 0;
    int n;
    if (bytes < 1024) {
        n = snprintf(out, cap, "%llu bytes", (unsigned long long)bytes);
    } else {
        double v  = (double)bytes / 1024.0;
        size_t u  = 0;
        while (v >= 1024.0 && u + 1 < sizeof(units) / sizeof(units[0])) {
            v /= 1024.0;
            u++;
        }
        n = snprintf(out, cap, "%llu bytes (%.*f %s)", (unsigned long long)bytes, v < 10.0 ? 2 : v < 100.0 ? 1 : 0,
                     v, units[u]);
    }
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

/* A scalar member as text: a string as it is, a number's lexeme, true or false; NULL otherwise */
static const char* scalar_text(const JsonValue* v) {
    if (!v) return NULL;
    if (v->type == JSON_STRING || v->type == JSON_NUMBER) return v->text;
    if (v->type == JSON_TRUE) return "true";
    if (v->type == JSON_FALSE) return "false";
    return NULL;
}

static void detail_line(Text* t, const char* label, const char* value) {
    if (!value || value[0] == '\0') return;
    text_str(t, label);
    text_str(t, ": ");
    text_value(t, value);
    text_str(t, "\n");
}

#define LISTING_DETAIL_MEMBERS 64 /* Of Hashes and of Metadata each: more are left out */

int listing_format_details(const char* json, size_t len, char* out, size_t cap) {
    if (!json || !out || cap == 0) return 0;
    out[0]       = '\0';
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return 0;
    const JsonValue* root = json_root(doc);
    const JsonValue* dir  = json_object_get(root, "IsDir");
    if (root->type != JSON_OBJECT || !dir || (dir->type != JSON_TRUE && dir->type != JSON_FALSE)) {
        json_free(doc);
        return 0;
    }
    Text t = {out, cap, 0, 0};
    detail_line(&t, "Name", json_string(json_object_get(root, "Name")));
    const JsonValue* bucket = json_object_get(root, "IsBucket");
    text_str(&t, dir->type == JSON_TRUE ? (bucket && bucket->type == JSON_TRUE ? "Type: bucket\n" : "Type: folder\n")
                                        : "Type: file\n");
    unsigned long long size = 0;
    if (dir->type == JSON_FALSE) {
        char bytes[64];
        if (json_u64(json_object_get(root, "Size"), &size) && listing_format_bytes(size, bytes, sizeof(bytes))) {
            detail_line(&t, "Size", bytes);
        } else {
            text_str(&t, "Size: unknown\n");
        }
    }
    detail_line(&t, "Modified", json_string(json_object_get(root, "ModTime")));
    detail_line(&t, "MIME type", json_string(json_object_get(root, "MimeType")));
    detail_line(&t, "Storage class", json_string(json_object_get(root, "Tier")));
    detail_line(&t, "ID", json_string(json_object_get(root, "ID")));
    detail_line(&t, "Original ID", json_string(json_object_get(root, "OrigID")));
    const JsonValue* hashes = json_object_get(root, "Hashes");
    unsigned shown          = 0;
    for (const JsonValue* h = hashes && hashes->type == JSON_OBJECT ? hashes->child : NULL; h; h = h->next) {
        const char* value = json_string(h);
        if (!value || value[0] == '\0') continue;
        if (++shown > LISTING_DETAIL_MEMBERS) break;
        text_str(&t, "Hash ");
        text_value(&t, h->key);
        text_str(&t, ": ");
        text_value(&t, value);
        text_str(&t, "\n");
    }
    const JsonValue* meta = json_object_get(root, "Metadata");
    shown                 = 0;
    for (const JsonValue* m = meta && meta->type == JSON_OBJECT ? meta->child : NULL; m; m = m->next) {
        const char* value = scalar_text(m);
        if (!value) continue;
        if (shown == 0) text_str(&t, "Metadata:\n");
        if (++shown > LISTING_DETAIL_MEMBERS) {
            text_str(&t, "  (more left out)\n");
            break;
        }
        text_str(&t, "  ");
        text_value(&t, m->key);
        text_str(&t, ": ");
        text_value(&t, value);
        text_str(&t, "\n");
    }
    json_free(doc);
    if (t.full) { /* Cut at a line's end, and say so */
        size_t keep = t.len;
        while (keep > 0 && out[keep - 1] != '\n') keep--;
        static const char more[] = "(more left out)\n";
        while (keep > 0 && keep + sizeof(more) > cap) {
            keep--;
            while (keep > 0 && out[keep - 1] != '\n') keep--;
        }
        if (keep + sizeof(more) <= cap) {
            memcpy(out + keep, more, sizeof(more));
        } else {
            out[keep] = '\0';
        }
    }
    return 1;
}

int listing_parse_size(const char* json, size_t len, uint64_t* count, uint64_t* bytes, uint64_t* sizeless) {
    if (!json || !count || !bytes || !sizeless) return 0;
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return 0;
    const JsonValue* root = json_root(doc);
    unsigned long long c = 0, b = 0, s = 0;
    int ok = root->type == JSON_OBJECT && json_u64(json_object_get(root, "count"), &c) &&
             json_u64(json_object_get(root, "bytes"), &b) && json_u64(json_object_get(root, "sizeless"), &s);
    json_free(doc);
    if (!ok) return 0;
    *count    = c;
    *bytes    = b;
    *sizeless = s;
    return 1;
}

int listing_parse_features(const char* json, size_t len, char* name, size_t name_cap, char* bucket, size_t bucket_cap) {
    if (!json || !name || !bucket || name_cap == 0 || bucket_cap == 0) return 0;
    name[0] = bucket[0] = '\0';
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return 0;
    const JsonValue* root = json_root(doc);
    int is_object    = root->type == JSON_OBJECT;
    const char* n    = is_object ? json_string(json_object_get(root, "Name")) : NULL;
    const char* path = is_object ? json_string(json_object_get(root, "Root")) : NULL;
    size_t n_len     = n ? strcspn(n, "{") : 0;
    int ok           = n_len > 0 && n_len < name_cap && path != NULL;
    if (ok) {
        memcpy(name, n, n_len);
        name[n_len] = '\0';
        while (*path == '/') path++;
        size_t b_len = strcspn(path, "/");
        if (b_len < bucket_cap) {
            memcpy(bucket, path, b_len);
            bucket[b_len] = '\0';
        }
    }
    json_free(doc);
    return ok;
}

int listing_parse_about(const char* json, size_t len, ListingAbout* out) {
    if (!json || !out) return 0;
    static const char* const names[] = {"total", "used", "trashed", "other", "free", "objects"};
    uint64_t* fields[] = {&out->total, &out->used, &out->trashed, &out->other, &out->free, &out->objects};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) *fields[i] = LISTING_SIZE_UNKNOWN;
    JsonDoc* doc = json_parse(json, len);
    if (!doc) return 0;
    const JsonValue* root = json_root(doc);
    int ok = root->type == JSON_OBJECT;
    for (size_t i = 0; ok && i < sizeof(fields) / sizeof(fields[0]); ++i) {
        const JsonValue* v = json_object_get(root, names[i]);
        unsigned long long n = 0;
        if (!v) continue; /* rclone leaves out what the remote does not tell */
        if (v->type != JSON_NUMBER) {
            ok = 0;
        } else if (json_u64(v, &n) && n != LISTING_SIZE_UNKNOWN) {
            *fields[i] = n;
        } /* A negative number (free = total - used over quota) or a fraction: that one is unknown */
    }
    json_free(doc);
    if (!ok) {
        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) *fields[i] = LISTING_SIZE_UNKNOWN;
    }
    return ok;
}
