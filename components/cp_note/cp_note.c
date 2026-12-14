#include "cp_note.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static const char *json_string_end(const char *p) {
    while (*++p != '"') {
        if ((unsigned char)*p < 32)
            return NULL;
        if (*p == '\\') {
            if (*++p == 'u') {
                for (int i = 0; i < 4; i++)
                    if (!isxdigit((unsigned char)*++p))
                        return NULL;
            } else if (!*p || !strchr("\"\\/bfnrt", *p))
                return NULL;
        }
    }
    return p + 1;
}

static const char *json_literal_end(const char *p) {
    if (!strncmp(p, "true", 4) || !strncmp(p, "null", 4))
        return p + 4;
    if (!strncmp(p, "false", 5))
        return p + 5;
    if (*p == '-')
        p++;
    if (*p == '0')
        p++;
    else {
        if (!isdigit((unsigned char)*p))
            return NULL;
        p += strspn(p, "0123456789");
    }
    if (*p == '.') {
        if (!isdigit((unsigned char)*++p))
            return NULL;
        p += strspn(p, "0123456789");
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-')
            p++;
        if (!isdigit((unsigned char)*p))
            return NULL;
        p += strspn(p, "0123456789");
    }
    return p;
}

/* Bounded by the cell byte limit. Avoid recursive descent on the display task. */
static const char *json_colors(const char *s, uint8_t *ink) {
    char close[CP_NOTE_MAX_SOURCE];
    unsigned depth = 0;
    enum { VALUE, KEY, COLON, AFTER } state = VALUE;
    const char *p = s;
    for (;;) {
        p += strspn(p, " \t\r\n");
        const char *start = p;
        int color = CP_INK_JSON;
        if (!*p)
            return NULL;
        if (state == AFTER) {
            if (*p == close[depth - 1]) {
                depth--;
                p++;
            } else if (*p == ',') {
                state = close[depth - 1] == '}' ? KEY : VALUE;
                p++;
            } else
                return NULL;
        } else if (state == COLON) {
            if (*p++ != ':')
                return NULL;
            state = VALUE;
        } else if (*p == '"') {
            color = state == KEY ? CP_INK_KEY : CP_INK_STRING;
            p = json_string_end(p);
            state = state == KEY ? COLON : AFTER;
        } else if (state == KEY)
            return NULL;
        else if (*p == '{' || *p == '[') {
            state = *p == '{' ? KEY : VALUE;
            close[depth++] = *p++ == '{' ? '}' : ']';
            p += strspn(p, " \t\r\n");
            if (*p == close[depth - 1]) {
                depth--;
                p++;
                state = AFTER;
            }
        } else {
            p = json_literal_end(p);
            color = CP_INK_LITERAL;
            state = AFTER;
        }
        if (!p)
            return NULL;
        memset(ink + (start - s), color, p - start);
        if (!depth)
            return p;
    }
}

static bool ident_byte(unsigned char c) { return isalnum(c) || c == '_' || c == '$' || c >= 128; }

void cp_note_highlight(const char *text, bool code, uint8_t ink[CP_NOTE_MAX_SOURCE]) {
    memset(ink, 0, CP_NOTE_MAX_SOURCE);
    if (strlen(text) >= CP_NOTE_MAX_SOURCE)
        return;
    const char *end = json_colors(text, ink);
    if (end && !end[strspn(end, " \t\r\n")])
        return;
    memset(ink, 0, CP_NOTE_MAX_SOURCE);
    if (!code)
        return;
    for (const char *p = text; *p;) {
        const char *start = p;
        if (*p == '/' && p[1] == '/')
            p += strcspn(p, "\n");
        else if (*p == '/' && p[1] == '*') {
            end = strstr(p + 2, "*/");
            if (!end)
                return;
            p = end + 2;
        } else if (*p == '\'' || *p == '"' || *p == '\x60') {
            char quote = *p++;
            while (*p && *p != quote) {
                if (*p == '\\' && p[1])
                    p++;
                p++;
            }
            if (*p)
                p++;
        } else if (*p == '{' || *p == '[') {
            end = json_colors(p, ink + (p - text));
            if (end)
                p = end;
            else {
                memset(ink + (p - text), 0, strlen(p));
                p++;
            }
        } else if (ident_byte(*p)) {
            while (ident_byte(*p))
                p++;
            if (*p == '.') {
                p++;
                while (ident_byte(*p))
                    p++;
            }
            if ((start == text || start[-1] != '.') && cp_qjs_is_api(start, p - start))
                memset(ink + (start - text), CP_INK_API, p - start);
        } else
            p++;
    }
}

void cp_note_init(cp_note_t *n) {
    if (!n) {
        return;
    }
    memset(n, 0, sizeof(*n));
    /* Default 3 starter cells matching cp_core initial note_cells=3 */
    snprintf(n->cells[0].source, sizeof(n->cells[0].source), "# Field Notes");
    snprintf(n->cells[1].source, sizeof(n->cells[1].source), "= const vref = 3.3; vref * 1000");
    snprintf(n->cells[2].source, sizeof(n->cells[2].source), "= (vref / 2).toFixed(2) + 'V'");
    n->count = 3;
    n->cursor = 0;
    n->caret = (uint16_t)strlen(n->cells[0].source);
}

bool cp_note_is_code_cell(const cp_note_cell_t *cell) { return cell && cell->source[0] == '='; }

const char *cp_note_code_body(const cp_note_cell_t *cell) {
    if (!cp_note_is_code_cell(cell)) {
        return "";
    }
    const char *p = cell->source + 1;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

int cp_note_add_cell(cp_note_t *n, cp_world_t *w, const char *source) {
    if (!n || n->count >= CP_NOTE_MAX_CELLS) {
        return -1;
    }
    if (w) {
        cp_event_t ev = {CP_EV_NOTE_ADD_CELL, 0, 0};
        if (!cp_apply(w, ev)) {
            return -1;
        }
    }
    int idx = n->count++;
    memset(&n->cells[idx], 0, sizeof(n->cells[idx]));
    if (source) {
        snprintf(n->cells[idx].source, sizeof(n->cells[idx].source), "%s", source);
    }
    n->cursor = idx;
    n->caret = (uint16_t)strlen(n->cells[idx].source);
    n->dirty = true;
    return idx;
}

bool cp_note_set_cell(cp_note_t *n, int idx, const char *source) {
    if (!n || idx < 0 || idx >= n->count || !source) {
        return false;
    }
    /* Only source is mutable; immutable => output is updated exclusively by eval. */
    cp_note_cell_t *cell = &n->cells[idx];
    if (strncmp(cell->source, source, sizeof(cell->source) - 1) != 0) {
        cell->output_stale = cell->has_output;
        n->dirty = true;
    }
    snprintf(cell->source, sizeof(cell->source), "%s", source);
    if (idx == n->cursor) {
        n->caret = (uint16_t)strlen(n->cells[idx].source);
    }
    return true;
}

bool cp_note_append_text(cp_note_t *n, int idx, const char *utf8, size_t len) {
    if (!n || idx < 0 || idx >= n->count || !utf8) {
        return false;
    }
    char *dst = n->cells[idx].source;
    size_t cur = strlen(dst);
    size_t cap = sizeof(n->cells[idx].source) - 1u;
    if (cur >= cap) {
        return false;
    }
    size_t copy = len;
    if (cur + copy > cap) {
        copy = cap - cur;
        /* Avoid splitting a multi-byte UTF-8 sequence at the boundary */
        while (copy > 0u && (((unsigned char)utf8[copy] & 0xC0u) == 0x80u)) {
            copy--;
        }
    }
    if (copy > 0u) {
        memcpy(dst + cur, utf8, copy);
        dst[cur + copy] = '\0';
        n->cells[idx].output_stale = n->cells[idx].has_output;
        n->dirty = true;
        if (idx == n->cursor) {
            n->caret = (uint16_t)(cur + copy);
        }
    }
    return true;
}

bool cp_note_backspace(cp_note_t *n, int idx) {
    if (!n || idx < 0 || idx >= n->count) {
        return false;
    }
    char *s = n->cells[idx].source;
    size_t len = strlen(s);
    if (len == 0u) {
        return false;
    }
    /* Walk back over UTF-8 continuation bytes (10xxxxxx) to remove one whole codepoint */
    size_t pos = len - 1u;
    while (pos > 0u && (((unsigned char)s[pos] & 0xC0u) == 0x80u)) {
        pos--;
    }
    s[pos] = '\0';
    n->cells[idx].output_stale = n->cells[idx].has_output;
    n->dirty = true;
    if (idx == n->cursor) {
        n->caret = (uint16_t)pos;
    }
    return true;
}

bool cp_note_move_cursor(cp_note_t *n, cp_world_t *w, int delta) {
    if (!n || n->count <= 0) {
        return false;
    }
    if (delta < -n->cursor || delta >= n->count - n->cursor) {
        return false;
    }
    int next = n->cursor + delta;
    if (w) {
        cp_event_t ev = {CP_EV_NOTE_MOVE_CELL, next - w->note_cursor, 0};
        if (!cp_apply(w, ev)) {
            return false;
        }
    }
    n->cursor = next;
    if (delta) {
        n->caret = (uint16_t)strlen(n->cells[next].source);
    }
    return true;
}

static bool continuation(char ch) { return ((unsigned char)ch & 0xc0u) == 0x80u; }

static size_t next_character(const char *source, size_t offset) {
    if (source[offset]) {
        do {
            offset++;
        } while (continuation(source[offset]));
    }
    return offset;
}

static size_t previous_character(const char *source, size_t offset) {
    if (offset) {
        do {
            offset--;
        } while (offset && continuation(source[offset]));
    }
    return offset;
}

static size_t first_editable(const cp_note_cell_t *cell) {
    return cp_note_is_code_cell(cell) ? (size_t)(cp_note_code_body(cell) - cell->source) : 0;
}

static size_t line_start(const char *source, size_t first, size_t offset) {
    while (offset > first && source[offset - 1] != '\n') {
        offset--;
    }
    return offset;
}

static size_t line_end(const char *source, size_t offset) {
    return offset + strcspn(source + offset, "\n");
}

static cp_note_cell_t *selected_cell(cp_note_t *n) {
    return n && n->cursor >= 0 && n->cursor < n->count ? &n->cells[n->cursor] : NULL;
}

bool cp_note_caret_line_edge(cp_note_t *n, bool end) {
    cp_note_cell_t *cell = selected_cell(n);
    if (!cell) {
        return false;
    }
    size_t offset = end ? line_end(cell->source, n->caret)
                        : line_start(cell->source, first_editable(cell), n->caret);
    n->caret = (uint16_t)offset;
    return true;
}

bool cp_note_move_caret(cp_note_t *n, cp_world_t *w, int columns, int rows) {
    cp_note_cell_t *cell = selected_cell(n);
    if (!cell || (!columns && !rows)) {
        return false;
    }
    const char *source = cell->source;
    size_t first = first_editable(cell);
    size_t offset = n->caret;
    if (columns) {
        if (columns < 0 ? offset > first : source[offset] != '\0') {
            n->caret = (uint16_t)(columns < 0 ? previous_character(source, offset)
                                              : next_character(source, offset));
            return true;
        }
        if (!cp_note_move_cursor(n, w, columns < 0 ? -1 : 1)) {
            return false;
        }
        if (columns > 0) {
            n->caret = (uint16_t)first_editable(&n->cells[n->cursor]);
        }
        return true;
    }

    size_t start = line_start(source, first, offset);
    size_t end = line_end(source, offset);
    size_t column = 0;
    for (size_t pos = start; pos < offset; pos = next_character(source, pos)) {
        column++;
    }
    if (rows < 0 && start > first) {
        start = line_start(source, first, start - 1);
    } else if (rows > 0 && source[end]) {
        start = end + 1;
    } else {
        if (!cp_note_move_cursor(n, w, rows < 0 ? -1 : 1)) {
            return false;
        }
        cell = &n->cells[n->cursor];
        source = cell->source;
        first = first_editable(cell);
        start = rows < 0 ? line_start(source, first, n->caret) : first;
    }
    while (column && source[start] && source[start] != '\n') {
        start = next_character(source, start);
        column--;
    }
    n->caret = (uint16_t)start;
    return true;
}

bool cp_note_insert_at_caret(cp_note_t *n, const char *utf8, size_t len) {
    cp_note_cell_t *cell = selected_cell(n);
    if (!cell || !utf8) {
        return false;
    }
    char *source = cell->source;
    size_t used = strlen(source);
    if (!len || len >= CP_NOTE_MAX_SOURCE - used || memchr(utf8, '\0', len)) {
        return false;
    }
    memmove(source + n->caret + len, source + n->caret, used - n->caret + 1);
    memcpy(source + n->caret, utf8, len);
    cell->output_stale = cell->has_output;
    n->dirty = true;
    n->caret += (uint16_t)len;
    size_t first = first_editable(cell);
    if (n->caret < first) {
        n->caret = (uint16_t)first;
    }
    return true;
}

bool cp_note_erase_at_caret(cp_note_t *n) {
    cp_note_cell_t *cell = selected_cell(n);
    if (!cell) {
        return false;
    }
    size_t first = first_editable(cell);
    if (n->caret <= first) {
        if (first && !cell->source[first]) {
            cell->source[0] = '\0';
            n->caret = 0;
            cell->output_stale = cell->has_output;
            n->dirty = true;
            return true;
        }
        return false;
    }
    size_t previous = previous_character(cell->source, n->caret);
    memmove(cell->source + previous, cell->source + n->caret, strlen(cell->source + n->caret) + 1);
    n->caret = (uint16_t)previous;
    cell->output_stale = cell->has_output;
    n->dirty = true;
    return true;
}

void cp_note_next_name(cp_note_t *n) {
    cp_qjs_session_names(n->session, ++n->name_offset, n->names, sizeof(n->names));
    if (!n->names[0]) {
        n->name_offset = 0;
        cp_qjs_session_names(n->session, 0, n->names, sizeof(n->names));
    }
}

void cp_note_reset_session(cp_note_t *n) {
    cp_qjs_session_close(&n->session);
    n->names[0] = 0;
    n->name_offset = 0;
}

static void store_output(cp_note_t *n, int target_idx, const cp_qjs_result_t *res) {
    bool ok = res->ok;
    cp_note_cell_t *cell = &n->cells[target_idx];
    if (!res->rejected_by_core) {
        cell->has_output = true;
        cell->output_is_error = !ok;
        cell->output_stale = false;
        n->dirty = true;
        cell->last_elapsed_ms = res->elapsed_ms;
        if (ok) {
            if (res->stdout_buf[0] != '\0' && strcmp(res->value, "undefined") == 0) {
                /* Trim trailing newline for single-line => display */
                snprintf(cell->output, sizeof(cell->output), "%.*s",
                         (int)(sizeof(cell->output) - 1u), res->stdout_buf);
                size_t len = strlen(cell->output);
                while (len > 0u &&
                       (cell->output[len - 1u] == '\n' || cell->output[len - 1u] == '\r')) {
                    cell->output[--len] = '\0';
                }
            } else {
                snprintf(cell->output, sizeof(cell->output), "%s", res->value);
            }
        } else {
            snprintf(cell->output, sizeof(cell->output), "%s", res->error);
        }
    }
}

bool cp_note_eval_cell(cp_note_t *n, cp_world_t *w, int target_idx, bool run_down,
                       const cp_qjs_opts_t *opts, cp_qjs_result_t *out_res) {
    if (!n || !w || target_idx < 0 || target_idx >= n->count)
        return false;
    cp_qjs_result_t local;
    cp_qjs_result_t *res = out_res ? out_res : &local;
    bool ran = false;
    for (int i = target_idx; i < (run_down ? n->count : target_idx + 1); i++) {
        if (!cp_note_is_code_cell(&n->cells[i]))
            continue;
        bool ok =
            cp_qjs_session_eval(&n->session, w, cp_note_code_body(&n->cells[i]), i, opts, res);
        if (res->rejected_by_core)
            return false;
        n->name_offset = 0;
        cp_qjs_session_names(n->session, 0, n->names, sizeof(n->names));
        store_output(n, i, res);
        w->note_has_output = true;
        if (!cp_note_move_cursor(n, w, i - n->cursor) || !ok)
            return false;
        ran = true;
    }
    return ran;
}

size_t cp_note_export_text(const cp_note_t *n, char *buf, size_t buf_size) {
    if (!n || !buf || buf_size == 0u) {
        return 0u;
    }
    size_t pos = 0u;
    buf[0] = '\0';
    for (int i = 0; i < n->count; i++) {
        const cp_note_cell_t *c = &n->cells[i];
        int w1 = snprintf(buf + pos, buf_size - pos, "%s\n", c->source);
        if (w1 < 0) {
            break;
        }
        pos += ((size_t)w1 < buf_size - pos) ? (size_t)w1 : (buf_size - pos - 1u);
        if (c->has_output && pos + 1u < buf_size) {
            int w2 = snprintf(buf + pos, buf_size - pos, "%s %s\n",
                              c->output_is_error ? "=> ERR:" : "=>", c->output);
            if (w2 < 0) {
                break;
            }
            pos += ((size_t)w2 < buf_size - pos) ? (size_t)w2 : (buf_size - pos - 1u);
        }
    }
    return pos;
}

static size_t append_escaped_line(char *buf, size_t pos, size_t buf_size, const char *prefix,
                                  const char *text) {
    if (pos + 1u >= buf_size) {
        return pos;
    }
    int wp = snprintf(buf + pos, buf_size - pos, "%s", prefix);
    if (wp > 0) {
        pos += ((size_t)wp < buf_size - pos) ? (size_t)wp : (buf_size - pos - 1u);
    }
    for (size_t i = 0u; text && text[i] != '\0' && pos + 2u < buf_size; i++) {
        char ch = text[i];
        if (ch == '\\') {
            buf[pos++] = '\\';
            buf[pos++] = '\\';
        } else if (ch == '\n') {
            buf[pos++] = '\\';
            buf[pos++] = 'n';
        } else if (ch == '\r') {
            buf[pos++] = '\\';
            buf[pos++] = 'r';
        } else {
            buf[pos++] = ch;
        }
    }
    if (pos + 1u < buf_size) {
        buf[pos++] = '\n';
    }
    buf[pos] = '\0';
    return pos;
}

static void unescape_line(const char *src, size_t src_len, char *dst, size_t dst_size) {
    if (dst_size == 0u) {
        return;
    }
    size_t j = 0u;
    for (size_t i = 0u; i < src_len && j + 1u < dst_size; i++) {
        if (src[i] == '\\' && i + 1u < src_len) {
            char nxt = src[++i];
            if (nxt == 'n') {
                dst[j++] = '\n';
            } else if (nxt == 'r') {
                dst[j++] = '\r';
            } else {
                dst[j++] = nxt;
            }
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

enum {
    NOTE_LINE_CAP =
        2 * (CP_NOTE_MAX_SOURCE > CP_NOTE_MAX_OUTPUT ? CP_NOTE_MAX_SOURCE : CP_NOTE_MAX_OUTPUT) +
        16,
};

typedef bool (*note_line_sink_t)(void *context, const char *line, size_t len);

static bool write_note(const cp_note_t *n, note_line_sink_t sink, void *context) {
    if (!n || n->count < 1 || n->count > CP_NOTE_MAX_CELLS) {
        return false;
    }
    char line[NOTE_LINE_CAP];
    int header = snprintf(line, sizeof(line), "# CPNOTE v1\n@cursor %d\n", n->cursor);
    if (header < 0 || !sink(context, line, (size_t)header)) {
        return false;
    }
    for (int i = 0; i < n->count; i++) {
        const cp_note_cell_t *cell = &n->cells[i];
        size_t len = append_escaped_line(line, 0, sizeof(line), "@cell ", cell->source);
        if (!sink(context, line, len)) {
            return false;
        }
        if (cell->has_output) {
            len = append_escaped_line(line, 0, sizeof(line),
                                      cell->output_is_error ? "@err " : "@out ", cell->output);
            if (!sink(context, line, len) ||
                (cell->output_stale && !sink(context, "@stale\n", 7))) {
                return false;
            }
        }
    }
    return true;
}

typedef struct {
    char *buf;
    size_t used;
    size_t cap;
} note_buffer_t;

static bool write_note_buffer(void *context, const char *line, size_t len) {
    note_buffer_t *out = context;
    if (len >= out->cap - out->used) {
        return false;
    }
    memcpy(out->buf + out->used, line, len);
    out->used += len;
    out->buf[out->used] = '\0';
    return true;
}

size_t cp_note_serialize(const cp_note_t *n, char *buf, size_t buf_size) {
    if (!buf || !buf_size) {
        return 0;
    }
    note_buffer_t out = {.buf = buf, .cap = buf_size};
    if (!write_note(n, write_note_buffer, &out)) {
        buf[0] = '\0';
        return 0;
    }
    return out.used;
}

static bool read_note_line(cp_note_t *tmp, const char *line, size_t len) {
    if (len && line[len - 1] == '\r') {
        len--;
    }
    if (len >= 8 && memcmp(line, "@cursor ", 8) == 0) {
        unsigned cursor = 0;
        for (size_t i = 8; i < len && line[i] >= '0' && line[i] <= '9'; i++) {
            cursor = cursor * 10 + (unsigned)(line[i] - '0');
            if (cursor >= CP_NOTE_MAX_CELLS) {
                cursor = CP_NOTE_MAX_CELLS - 1;
                break;
            }
        }
        tmp->cursor = (int)cursor;
    } else if (len >= 6 && memcmp(line, "@cell ", 6) == 0) {
        if (tmp->count == CP_NOTE_MAX_CELLS) {
            return false;
        }
        cp_note_cell_t *cell = &tmp->cells[tmp->count++];
        unescape_line(line + 6, len - 6, cell->source, sizeof(cell->source));
    } else if (tmp->count) {
        cp_note_cell_t *cell = &tmp->cells[tmp->count - 1];
        bool output = len >= 5 && memcmp(line, "@out ", 5) == 0;
        bool error = len >= 5 && memcmp(line, "@err ", 5) == 0;
        if (output || error) {
            cell->has_output = true;
            cell->output_is_error = error;
            unescape_line(line + 5, len - 5, cell->output, sizeof(cell->output));
        } else if (len == 6 && memcmp(line, "@stale", 6) == 0) {
            cell->output_stale = cell->has_output;
        }
    }
    return true;
}

static bool apply_loaded_note(cp_note_t *n, cp_world_t *w, cp_note_t *tmp) {
    if (!tmp->count) {
        return false;
    }
    if (tmp->cursor >= tmp->count) {
        tmp->cursor = tmp->count - 1;
    }
    tmp->caret = (uint16_t)strlen(tmp->cells[tmp->cursor].source);
    cp_note_reset_session(n);
    *n = *tmp;
    if (w) {
        w->note_cells = tmp->count;
        w->note_cursor = tmp->cursor;
    }
    return true;
}

bool cp_note_deserialize(cp_note_t *n, cp_world_t *w, const char *data, size_t len) {
    if (!n || !data || len < 11 || memcmp(data, "# CPNOTE v1", 11) != 0) {
        return false;
    }
    cp_note_t *tmp = calloc(1, sizeof(*tmp));
    if (!tmp) {
        return false;
    }
    bool ok = true;
    while (len && ok) {
        const char *newline = memchr(data, '\n', len);
        size_t line_len = newline ? (size_t)(newline - data) : len;
        ok = read_note_line(tmp, data, line_len);
        size_t consumed = line_len + (newline != NULL);
        data += consumed;
        len -= consumed;
    }
    ok = ok && apply_loaded_note(n, w, tmp);
    free(tmp);
    return ok;
}

static bool write_note_file(void *context, const char *line, size_t len) {
    return fwrite(line, 1, len, context) == len;
}

bool cp_note_save_file(const cp_note_t *n, const char *path) {
    if (!n || !path || !*path) {
        return false;
    }
    size_t len = strlen(path) + sizeof(".tmp");
    char *staged = malloc(len);
    if (!staged) {
        return false;
    }
    snprintf(staged, len, "%s.tmp", path);
    FILE *fp = fopen(staged, "wb");
    bool ok = false;
    if (fp) {
        ok = write_note(n, write_note_file, fp);
        ok = fclose(fp) == 0 && ok;
        if (ok) {
#ifdef _WIN32
            ok = MoveFileExA(staged, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
            ok = rename(staged, path) == 0;
#endif
        }
        if (!ok) {
            remove(staged);
        }
    }
    free(staged);
    return ok;
}

bool cp_note_load_file(cp_note_t *n, cp_world_t *w, const char *path) {
    if (!n || !path || !*path) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    char line[NOTE_LINE_CAP];
    cp_note_t *tmp = calloc(1, sizeof(*tmp));
    bool ok = tmp && fgets(line, sizeof(line), fp) && strncmp(line, "# CPNOTE v1", 11) == 0;
    while (ok && fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        bool has_newline = len && line[len - 1] == '\n';
        ok = (has_newline || feof(fp)) && read_note_line(tmp, line, len - has_newline);
    }
    ok = ok && !ferror(fp);
    ok = fclose(fp) == 0 && ok;
    ok = ok && apply_loaded_note(n, w, tmp);
    free(tmp);
    return ok;
}
