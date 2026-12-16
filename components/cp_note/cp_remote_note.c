#include "cp_remote_note.h"

#include <string.h>

static bool continuation(char c) { return ((unsigned char)c & 0xc0u) == 0x80u; }

static size_t prefix(const char *s, size_t limit) {
    size_t n = strlen(s);
    if (n <= limit)
        return n;
    while (limit && continuation(s[limit]))
        limit--;
    return limit;
}

void cp_remote_note_begin(cp_remote_note_t *n, const char *source, bool watching) {
    memset(n, 0, sizeof(*n));
    n->status = CP_REMOTE_RUNNING;
    n->watching = watching;
    n->visible = true;
    size_t len = prefix(source, sizeof(n->source) - 1);
    memcpy(n->source, source, len);
}

void cp_remote_note_log(cp_remote_note_t *n, const char *text) {
    if (n->status == CP_REMOTE_EMPTY || !text || !*text)
        return;
    size_t len = prefix(text, sizeof(n->output) - 2);
    if (text[len])
        n->dropped = true;
    while (n->output_len + len + 1 >= sizeof(n->output)) {
        char *next = strchr(n->output, '\n');
        size_t removed = next ? (size_t)(next + 1 - n->output) : n->output_len;
        memmove(n->output, n->output + removed, n->output_len - removed + 1);
        n->output_len -= removed;
        n->dropped = true;
        n->row = 0;
    }
    memcpy(n->output + n->output_len, text, len);
    n->output_len += len;
    if (n->output[n->output_len - 1] != '\n')
        n->output[n->output_len++] = '\n';
    n->output[n->output_len] = 0;
}

void cp_remote_note_finish(cp_remote_note_t *n, bool ok, const char *out, const char *result) {
    if (n->status != CP_REMOTE_RUNNING)
        return;
    cp_remote_note_log(n, out);
    cp_remote_note_log(n, ok ? "=>" : "ERR");
    cp_remote_note_log(n, result && *result ? result : "(no value)");
    n->status = ok ? CP_REMOTE_OK : CP_REMOTE_ERROR;
}

const char *cp_remote_note_row(const char *p, unsigned columns, char row[CP_REMOTE_ROW_CAP]) {
    if (!p || !*p || columns < 2) {
        row[0] = 0;
        return NULL;
    }
    unsigned width = 0;
    size_t used = 0;
    while (*p && *p != '\n') {
        const char *start = p++;
        while (continuation(*p))
            p++;
        size_t len = (size_t)(p - start);
        unsigned glyph = len > 1 || *start == '\t' ? 2u : 1u;
        if (width + glyph > columns || used + (len > glyph ? len : glyph) >= CP_REMOTE_ROW_CAP) {
            p = start;
            if (used == 0)
                p++; /* Always make progress on malformed UTF-8. */
            break;
        }
        if (*start == '\t') {
            row[used++] = ' ';
            row[used++] = ' ';
        } else if ((unsigned char)*start >= 32 && *start != 127) {
            memcpy(row + used, start, len);
            used += len;
        }
        width += glyph;
    }
    if (*p == '\n')
        p++;
    row[used] = 0;
    return *p ? p : NULL;
}

unsigned cp_remote_note_rows(const char *p, unsigned columns) {
    char row[CP_REMOTE_ROW_CAP];
    unsigned count = 0;
    while (p && *p) {
        count++;
        p = cp_remote_note_row(p, columns, row);
    }
    return count;
}

bool cp_remote_note_key(cp_remote_note_t *n, int scroll, bool toggle, bool close, unsigned columns) {
    if (!n->visible)
        return false;
    if (close) {
        n->visible = false;
    } else if (toggle) {
        n->output_view = !n->output_view;
        n->row = 0;
    } else if (scroll < 0 && n->row) {
        n->row--;
    } else if (scroll > 0) {
        const char *p = n->output_view ? n->output : n->source;
        if (n->row + 1 < cp_remote_note_rows(p, columns))
            n->row++;
    }
    return true; /* Do not forward editor keys into the user's local notebook. */
}
