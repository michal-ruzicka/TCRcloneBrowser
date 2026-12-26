#pragma once
#include <stddef.h>
#include <stdint.h>

/*
 * RFC 3339 timestamps as rclone writes them ("2026-12-21T15:16:03.2467461+01:00", Go's RFC3339Nano).
 *
 * Portable C11 with no Win32 dependency, so the listing parser built on it (listing.c) can be
 * tested on any platform. The calendar is checked here rather than by SystemTimeToFileTime, so
 * every platform rejects the same dates.
 */

/* 100-nanosecond ticks between 1601-01-01 (the FILETIME epoch) and 1970-01-01 */
#define TIMESTAMP_UNIX_EPOCH_TICKS 116444736000000000ULL

typedef struct {
    int year, month, day;      /* Wall-clock date as written, in the timestamp's own zone */
    int hour, minute, second;  /* Wall-clock time as written (a leap second stays 60) */
    int offset_minutes;        /* Zone offset east of UTC; 0 for "Z" or no zone */
    int has_zone;              /* 1 when the text named a zone ("Z" included) */
    uint32_t nanosecond;       /* Fraction of the second, truncated to nanoseconds */
    uint64_t utc_ticks;        /* The instant in 100 ns ticks since 1601-01-01 UTC (a FILETIME); for a
                                  label without a zone (timestamp_parse_label) 0: the caller places it */
} Timestamp;

#define TIMESTAMP_TICKS_PER_MS 10000ULL

/*
 * Parses a complete RFC 3339 timestamp: "YYYY-MM-DDTHH:MM:SS" ('t' or ' ' also separate date and
 * time), an optional fraction of at least one digit, and an optional zone "Z", "+HH", "+HHMM" or
 * "+HH:MM"; nothing may follow. Rejects invalid calendar dates (February 30, February 29 of a
 * common year), years before 1601 and instants before the FILETIME epoch. A leap second (:60) is
 * accepted and counted as :59. Returns 1 on success, 0 otherwise (`*out` is then zeroed).
 */
int timestamp_parse(const char* text, Timestamp* out);

/* Orders two parsed timestamps by the instant they denote (nanosecond precision): <0, 0, >0 */
int timestamp_compare(const Timestamp* a, const Timestamp* b);

/*
 * Times the plugin shows a remote as of, to the millisecond (what S3 and B2 record).
 *
 * The label in a folder name, `strict`: "YYYY-MM-DD HH.MM.SS", optionally ".mmm" (three digits),
 * optionally " +HHMM" or " -HHMM" (no ':', which no file name may hold).
 *
 * What is typed in the dialog, not `strict`: "YYYY-MM-DD", optionally followed by ' ' or 'T' and
 * "HH:MM", ":SS" and ".m" to ".mmm" ('.' for ':' as well, one digit enough for hours, minutes and
 * seconds), then optionally a zone "Z", "+HH", "+HHMM" or "+HH:MM" ('-' as well), with or without a
 * space before it; spaces around it all are ignored.
 *
 * Years 1970 to 9999 only (the instant too, for a label with a zone). `len` counts the characters
 * of `text`, which needs no terminator. Without a zone the fields are local time and utc_ticks is
 * 0: the caller places them (Windows knows the rules of the local zone). Returns 1 on success.
 */
int timestamp_parse_label(const char* text, size_t len, int strict, Timestamp* out);

/* Styles of timestamp_format_label */
#define TIMESTAMP_LABEL_FOLDER 0 /* "YYYY-MM-DD HH.MM.SS[.mmm] +HHMM": a folder's label */
#define TIMESTAMP_LABEL_TYPED  1 /* "YYYY-MM-DD HH:MM:SS[.mmm] +HH:MM": what the dialog proposes */
#define TIMESTAMP_LABEL_MS     2 /* Or'ed in: ".mmm" also for a whole second, so that labels align */

/*
 * The instant `utc_ticks` as a label in the zone `offset_minutes` east of UTC ("+0000" for UTC),
 * milliseconds only when not 0 (unless TIMESTAMP_LABEL_MS). Returns the length written, 0 when
 * `cap` is too small or the instant lies outside the years 1601 to 9999.
 */
size_t timestamp_format_label(uint64_t utc_ticks, int offset_minutes, int style, char* out, size_t cap);

/*
 * The instant `utc_ticks` for --s3-version-at and --b2-version-at, "YYYY-MM-DDTHH:MM:SS.mmm999999Z":
 * the end of its millisecond, so that a version stored in that millisecond is included however
 * finely the backend records it (a label names the millisecond it falls in). 30 characters; 0
 * when `cap` is too small or the year is not 1970 to 9999.
 */
size_t timestamp_format_rclone(uint64_t utc_ticks, char* out, size_t cap);
