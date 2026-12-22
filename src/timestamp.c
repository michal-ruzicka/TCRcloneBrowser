#include "timestamp.h"
#include <stdio.h>
#include <string.h>

#define TICKS_PER_SECOND 10000000ULL

/* Value of `count` ASCII digits at `s`, or -1 if any of them is not a digit */
static int fixed_digits(const char* s, int count) {
    int value = 0;
    for (int i = 0; i < count; ++i) {
        if (s[i] < '0' || s[i] > '9') return -1;
        value = value * 10 + (s[i] - '0');
    }
    return value;
}

static int is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

static int days_in_month(int year, int month) {
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month == 2 && is_leap_year(year) ? 29 : days[month - 1];
}

/* Days from 1601-01-01 to the given proleptic Gregorian date (year >= 1601) */
static int64_t days_since_1601(int year, int month, int day) {
    int64_t y = year - 1601;
    int64_t days = y * 365 + y / 4 - y / 100 + y / 400;
    for (int m = 1; m < month; ++m) days += days_in_month(year, m);
    return days + (day - 1);
}

int timestamp_parse(const char* text, Timestamp* out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!text || strlen(text) < 19) return 0;
    if (text[4] != '-' || text[7] != '-' || (text[10] != 'T' && text[10] != 't' && text[10] != ' ') ||
        text[13] != ':' || text[16] != ':') {
        return 0;
    }

    Timestamp ts;
    memset(&ts, 0, sizeof(ts));
    ts.year   = fixed_digits(text + 0, 4);
    ts.month  = fixed_digits(text + 5, 2);
    ts.day    = fixed_digits(text + 8, 2);
    ts.hour   = fixed_digits(text + 11, 2);
    ts.minute = fixed_digits(text + 14, 2);
    ts.second = fixed_digits(text + 17, 2);
    if (ts.year < 1601 || ts.month < 1 || ts.month > 12 || ts.day < 1 ||
        ts.day > days_in_month(ts.year, ts.month) || ts.hour < 0 || ts.hour > 23 || ts.minute < 0 ||
        ts.minute > 59 || ts.second < 0 || ts.second > 60) {
        return 0;
    }

    /* Optional fraction: nanoseconds for ordering, the FILETIME keeps 100 ns of it */
    const char* p = text + 19;
    if (*p == '.') {
        ++p;
        if (*p < '0' || *p > '9') return 0; /* "." needs at least one digit */
        uint32_t scale = 100000000u;
        while (*p >= '0' && *p <= '9') {
            ts.nanosecond += (uint32_t)(*p - '0') * scale;
            scale /= 10u;
            ++p;
        }
    }

    if (*p == 'Z' || *p == 'z') {
        ++p;
        ts.has_zone = 1;
    } else if (*p == '+' || *p == '-') {
        int sign = *p == '+' ? 1 : -1;
        ++p;
        int tz_h = fixed_digits(p, 2);
        if (tz_h < 0 || tz_h > 23) return 0;
        p += 2;
        int tz_m = 0;
        if (*p != '\0') {
            if (*p == ':') ++p;
            tz_m = fixed_digits(p, 2);
            if (tz_m < 0 || tz_m > 59) return 0;
            p += 2;
        }
        ts.offset_minutes = sign * (tz_h * 60 + tz_m);
        ts.has_zone       = 1;
    }
    if (*p != '\0') return 0; /* Trailing characters: not a timestamp rclone writes */

    int64_t local_seconds = days_since_1601(ts.year, ts.month, ts.day) * 86400 + ts.hour * 3600 +
                            ts.minute * 60 + (ts.second == 60 ? 59 : ts.second);
    int64_t utc_seconds = local_seconds - (int64_t)ts.offset_minutes * 60;
    if (utc_seconds < 0) return 0; /* Would precede the FILETIME epoch */
    ts.utc_ticks = (uint64_t)utc_seconds * TICKS_PER_SECOND + ts.nanosecond / 100u;

    *out = ts;
    return 1;
}

int timestamp_compare(const Timestamp* a, const Timestamp* b) {
    uint64_t sa = a->utc_ticks / TICKS_PER_SECOND, sb = b->utc_ticks / TICKS_PER_SECOND;
    if (sa != sb) return sa < sb ? -1 : 1;
    if (a->nanosecond != b->nanosecond) return a->nanosecond < b->nanosecond ? -1 : 1;
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Labels: the times the plugin shows a remote as of                                          */
/* ------------------------------------------------------------------------------------------ */

#define LABEL_YEAR_MIN 1970
#define LABEL_YEAR_MAX 9999
#define SECONDS_1601_TO_1970 11644473600LL

static int is_digit(char c) {
    return c >= '0' && c <= '9';
}

/*
 * The zone at the end of text[0..*len): "Z" (not `strict`), "+HHMM", or not `strict` "+HH",
 * "+HH:MM"; '-' as well. Found only after the date (beyond its 10 characters), so a date's '-' is
 * no zone. *len then ends before the zone and the spaces before it (`strict`: exactly one). Returns
 * 0 for a zone that is not one, 1 otherwise (also without a zone).
 */
static int parse_label_zone(const char* text, size_t* len, int strict, Timestamp* ts) {
    size_t end = *len;
    if (end > 0 && (text[end - 1] == 'Z' || text[end - 1] == 'z')) {
        if (strict) return 0;
        ts->has_zone = 1;
        end--;
    } else {
        size_t i = end;
        while (i > 0 && (is_digit(text[i - 1]) || text[i - 1] == ':')) i--;
        if (i <= 10 || i == end || (text[i - 1] != '+' && text[i - 1] != '-')) return 1;
        const char* z = text + i;
        size_t zl     = end - i;
        int hours = -1, minutes = 0;
        if (zl == 2 && !strict) {
            hours = fixed_digits(z, 2);
        } else if (zl == 4) {
            hours   = fixed_digits(z, 2);
            minutes = fixed_digits(z + 2, 2);
        } else if (zl == 5 && z[2] == ':' && !strict) {
            hours   = fixed_digits(z, 2);
            minutes = fixed_digits(z + 3, 2);
        }
        if (hours < 0 || minutes < 0 || minutes > 59 || hours * 60 + minutes > 14 * 60) return 0;
        ts->offset_minutes = (text[i - 1] == '+' ? 1 : -1) * (hours * 60 + minutes);
        ts->has_zone       = 1;
        end                = i - 1;
    }
    if (strict) {
        if (end == 0 || text[end - 1] != ' ') return 0;
        end--;
    } else {
        while (end > 0 && text[end - 1] == ' ') end--;
    }
    *len = end;
    return 1;
}

int timestamp_parse_label(const char* text, size_t len, int strict, Timestamp* out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!text) return 0;
    if (!strict) {
        while (len > 0 && text[0] == ' ') {
            text++;
            len--;
        }
        while (len > 0 && text[len - 1] == ' ') len--;
    }
    Timestamp ts;
    memset(&ts, 0, sizeof(ts));
    if (!parse_label_zone(text, &len, strict, &ts)) return 0;

    /* Fields: year, month, day, hour, minute, second, millisecond */
    unsigned v[7] = {0, 0, 0, 0, 0, 0, 0};
    unsigned field = 0, digits = 0;
    for (size_t i = 0;; ++i) {
        char c = i < len ? text[i] : '\0';
        if (i < len && is_digit(c)) {
            unsigned max = field == 0 ? 4u : field == 6 ? 3u : 2u;
            if (++digits > max) return 0;
            v[field] = v[field] * 10u + (unsigned)(c - '0');
            continue;
        }
        unsigned min = field == 0 ? 4u : !strict ? 1u : field == 6 ? 3u : 2u;
        if (digits < min) return 0;
        if (field == 6) {
            for (; digits < 3; ++digits) v[6] *= 10u; /* ".5" is 500 ms */
        }
        if (i >= len) break;
        int separator = field < 2    ? c == '-'
                        : field == 2 ? (c == ' ' || (!strict && (c == 'T' || c == 't')))
                        : field < 5  ? (c == '.' || (!strict && c == ':'))
                        : field == 5 ? c == '.'
                                     : 0;
        if (!separator) return 0;
        field++;
        digits = 0;
    }
    if (strict ? field < 5 : (field != 2 && field < 4)) return 0;

    ts.year   = (int)v[0];
    ts.month  = (int)v[1];
    ts.day    = (int)v[2];
    ts.hour   = (int)v[3];
    ts.minute = (int)v[4];
    ts.second = (int)v[5];
    ts.nanosecond = v[6] * 1000000u;
    if (ts.year < LABEL_YEAR_MIN || ts.year > LABEL_YEAR_MAX || ts.month < 1 || ts.month > 12 || ts.day < 1 ||
        ts.day > days_in_month(ts.year, ts.month) || ts.hour > 23 || ts.minute > 59 || ts.second > 59) {
        return 0;
    }
    if (ts.has_zone) {
        int64_t local_seconds = days_since_1601(ts.year, ts.month, ts.day) * 86400 + ts.hour * 3600 + ts.minute * 60 +
                                ts.second;
        int64_t utc_seconds = local_seconds - (int64_t)ts.offset_minutes * 60;
        if (utc_seconds < SECONDS_1601_TO_1970 ||
            utc_seconds >= days_since_1601(LABEL_YEAR_MAX + 1, 1, 1) * 86400) {
            return 0;
        }
        ts.utc_ticks = (uint64_t)utc_seconds * TICKS_PER_SECOND + (uint64_t)v[6] * TIMESTAMP_TICKS_PER_MS;
    }
    *out = ts;
    return 1;
}

/* The calendar fields of `ticks` (100 ns since 1601-01-01, a wall clock), years up to 9999; 0 beyond */
static int fields_of_ticks(uint64_t ticks, Timestamp* t) {
    uint64_t seconds = ticks / TICKS_PER_SECOND;
    int64_t days     = (int64_t)(seconds / 86400);
    if (days >= days_since_1601(LABEL_YEAR_MAX + 1, 1, 1)) return 0;
    memset(t, 0, sizeof(*t));
    int year = 1601 + (int)(days / 146097) * 400; /* 400 years of the Gregorian calendar */
    days %= 146097;
    for (;;) {
        int64_t in_year = is_leap_year(year) ? 366 : 365;
        if (days < in_year) break;
        days -= in_year;
        year++;
    }
    int month = 1;
    while (days >= days_in_month(year, month)) days -= days_in_month(year, month++);
    t->year       = year;
    t->month      = month;
    t->day        = (int)days + 1;
    t->hour       = (int)(seconds % 86400 / 3600);
    t->minute     = (int)(seconds % 3600 / 60);
    t->second     = (int)(seconds % 60);
    t->nanosecond = (uint32_t)(ticks % TICKS_PER_SECOND) * 100u;
    return 1;
}

size_t timestamp_format_label(uint64_t utc_ticks, int offset_minutes, int style, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (offset_minutes < -14 * 60 || offset_minutes > 14 * 60) return 0;
    int64_t shift = (int64_t)offset_minutes * 60 * (int64_t)TICKS_PER_SECOND;
    if (shift < 0 && utc_ticks < (uint64_t)-shift) return 0;
    if (shift > 0 && utc_ticks > UINT64_MAX - (uint64_t)shift) return 0;
    Timestamp t;
    if (!fields_of_ticks(shift < 0 ? utc_ticks - (uint64_t)-shift : utc_ticks + (uint64_t)shift, &t)) return 0;
    int typed            = (style & TIMESTAMP_LABEL_TYPED) != 0;
    unsigned ms          = t.nanosecond / 1000000u;
    unsigned zone        = (unsigned)(offset_minutes < 0 ? -offset_minutes : offset_minutes);
    char fraction[8]     = "";
    if (ms != 0 || (style & TIMESTAMP_LABEL_MS) != 0) snprintf(fraction, sizeof(fraction), ".%03u", ms);
    int n = snprintf(out, cap, typed ? "%04d-%02d-%02d %02d:%02d:%02d%s %c%02u:%02u" : "%04d-%02d-%02d %02d.%02d.%02d%s %c%02u%02u",
                     t.year, t.month, t.day, t.hour, t.minute, t.second, fraction, offset_minutes < 0 ? '-' : '+',
                     zone / 60u, zone % 60u);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

size_t timestamp_format_rclone(uint64_t utc_ticks, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    Timestamp t;
    if (!fields_of_ticks(utc_ticks, &t) || t.year < LABEL_YEAR_MIN) return 0;
    int n = snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02d.%03u999999Z", t.year, t.month, t.day, t.hour, t.minute,
                     t.second, t.nanosecond / 1000000u);
    if (n != 30 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}
