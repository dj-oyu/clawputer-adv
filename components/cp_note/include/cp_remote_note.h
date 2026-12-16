#pragma once

#include <stdbool.h>
#include <stddef.h>

#define CP_REMOTE_SOURCE_CAP 4096u
#define CP_REMOTE_OUTPUT_CAP 1536u
#define CP_REMOTE_ROW_CAP 150u

typedef enum {
    CP_REMOTE_EMPTY, CP_REMOTE_RUNNING, CP_REMOTE_OK, CP_REMOTE_ERROR
} cp_remote_status_t;

/* One volatile receipt. It never owns a notebook cell, VM or file. */
typedef struct {
    char source[CP_REMOTE_SOURCE_CAP];
    char output[CP_REMOTE_OUTPUT_CAP];
    size_t output_len;
    unsigned row;
    cp_remote_status_t status;
    bool watching;
    bool visible;
    bool output_view;
    bool dropped;
} cp_remote_note_t;

void cp_remote_note_begin(cp_remote_note_t *n, const char *source, bool watching);
void cp_remote_note_log(cp_remote_note_t *n, const char *text);
void cp_remote_note_finish(cp_remote_note_t *n, bool ok, const char *out, const char *result);
bool cp_remote_note_key(cp_remote_note_t *n, int scroll, bool toggle, bool close, unsigned columns);
/* Read one wrapped visual row. No split UTF-8 characters. */
const char *cp_remote_note_row(const char *p, unsigned columns, char row[CP_REMOTE_ROW_CAP]);
unsigned cp_remote_note_rows(const char *p, unsigned columns);
