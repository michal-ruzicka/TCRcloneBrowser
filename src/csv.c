#include "csv.h"
#include <stdlib.h>
#include <string.h>

static void csv_put(CsvText* t, const char* text, size_t len) {
    if (t->failed) return;
    if (t->len + len + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 4096;
        while (cap < t->len + len + 1) cap *= 2;
        char* p = (char*)realloc(t->data, cap);
        if (!p) {
            t->failed = 1;
            return;
        }
        t->data = p;
        t->cap  = cap;
    }
    memcpy(t->data + t->len, text, len);
    t->len += len;
    t->data[t->len] = '\0';
}

/* Whether the character at `p` in `value` would start a formula in some reader's cell */
static int starts_formula(const char* value, const char* p) {
    return strchr("=+-@\t\r", *p) != NULL && (p == value || strchr(",;|\t\n\r\"", p[-1]) != NULL);
}

void csv_begin(CsvText* t, char separator) {
    t->separator = separator;
    t->column    = 0;
    csv_put(t, "\xEF\xBB\xBF", 3);
}

void csv_field(CsvText* t, const char* value) {
    if (t->column++ > 0) csv_put(t, &t->separator, 1);
    int quote = strchr(value, t->separator) || strchr(value, '"') || strchr(value, '\n') || strchr(value, '\r');
    if (quote) csv_put(t, "\"", 1);
    for (const char* p = value; *p; ++p) {
        if (starts_formula(value, p)) csv_put(t, "'", 1);
        csv_put(t, p, 1);
        if (*p == '"') csv_put(t, "\"", 1);
    }
    if (quote) csv_put(t, "\"", 1);
}

int csv_literal(const char* value) {
    for (const char* p = value; *p; ++p) {
        if (starts_formula(value, p)) return 0;
    }
    return 1;
}

void csv_end_record(CsvText* t) {
    csv_put(t, "\r\n", 2);
    t->column = 0;
}
