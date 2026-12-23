/*
 * CSV files the plugin makes (versions.csv, deleted.csv, remotes.csv), after TCResticBrowser's
 * snapshots.csv. Portable C, no Win32.
 */
#pragma once
#include <stddef.h>

/* A growing CSV text: zero it, then csv_begin(); free `data` with free() */
typedef struct {
    char* data;
    size_t len, cap;
    int failed;     /* Out of memory: the text is not complete */
    char separator; /* , ; | or a tab */
    int column;     /* Fields written in the current record */
} CsvText;

/* Starts with a UTF-8 byte-order mark, by which spreadsheets know the encoding */
void csv_begin(CsvText* t, char separator);

/*
 * One field (RFC 4180): quoted when it holds the separator, a quote or a line break, quotes
 * doubled. Names come from whoever stored the files, so as OWASP advises against CSV injection a
 * character that starts a formula (= + - @, tab, CR) gets an apostrophe before it where a cell
 * could begin: at the start, and after a character at which a reader with another separator would
 * split (, ; | tab, line break, quote).
 */
void csv_field(CsvText* t, const char* value);

/* 1 when csv_field() writes `value` without an apostrophe added: what is to be used literally */
int csv_literal(const char* value);

/* Ends the record */
void csv_end_record(CsvText* t);
