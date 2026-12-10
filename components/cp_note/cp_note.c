#include "cp_note.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    return idx;
}

bool cp_note_set_cell(cp_note_t *n, int idx, const char *source) {
    if (!n || idx < 0 || idx >= n->count || !source) {
        return false;
    }
    /* Only source is mutable; immutable => output is updated exclusively by eval. */
    snprintf(n->cells[idx].source, sizeof(n->cells[idx].source), "%s", source);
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
    return true;
}

bool cp_note_move_cursor(cp_note_t *n, cp_world_t *w, int delta) {
    if (!n || n->count <= 0) {
        return false;
    }
    int next = n->cursor + delta;
    if (next < 0 || next >= n->count) {
        return false;
    }
    if (w) {
        cp_event_t ev = {CP_EV_NOTE_MOVE_CELL, delta, 0};
        if (!cp_apply(w, ev)) {
            return false;
        }
    }
    n->cursor = next;
    return true;
}

bool cp_note_eval_cell(cp_note_t *n, cp_world_t *w, int target_idx, bool advance_after,
                       const cp_qjs_opts_t *opts, cp_qjs_result_t *out_res) {
    if (!n || !w || target_idx < 0 || target_idx >= n->count) {
        return false;
    }
    if (!cp_note_is_code_cell(&n->cells[target_idx])) {
        return false;
    }

    const char *replay[CP_NOTE_MAX_CELLS];
    size_t replay_count = 0u;
    for (int i = 0; i <= target_idx; i++) {
        if (cp_note_is_code_cell(&n->cells[i])) {
            replay[replay_count++] = cp_note_code_body(&n->cells[i]);
        }
    }

    cp_qjs_result_t local_res;
    cp_qjs_result_t *res = out_res ? out_res : &local_res;
    bool ok = cp_qjs_eval_cells(w, CP_QJS_NOTE, replay, replay_count, opts, res);

    cp_note_cell_t *cell = &n->cells[target_idx];
    if (!res->rejected_by_core) {
        cell->has_output = true;
        cell->output_is_error = !ok;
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

    n->cursor = target_idx;
    if (advance_after) {
        if (target_idx + 1 < n->count) {
            cp_note_move_cursor(n, w, 1);
        } else if (n->count < CP_NOTE_MAX_CELLS) {
            cp_note_add_cell(n, w, "");
        }
    }
    return ok;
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

size_t cp_note_serialize(const cp_note_t *n, char *buf, size_t buf_size) {
    if (!n || !buf || buf_size < 16u) {
        return 0u;
    }
    int hdr = snprintf(buf, buf_size, "# CPNOTE v1\n@cursor %d\n", n->cursor);
    if (hdr < 0) {
        return 0u;
    }
    size_t pos = ((size_t)hdr < buf_size) ? (size_t)hdr : (buf_size - 1u);
    for (int i = 0; i < n->count; i++) {
        const cp_note_cell_t *c = &n->cells[i];
        pos = append_escaped_line(buf, pos, buf_size, "@cell ", c->source);
        if (c->has_output) {
            pos = append_escaped_line(buf, pos, buf_size, c->output_is_error ? "@err " : "@out ",
                                      c->output);
        }
    }
    return pos;
}

bool cp_note_deserialize(cp_note_t *n, cp_world_t *w, const char *data, size_t len) {
    if (!n || !data || len < 11u) {
        return false;
    }
    if (strncmp(data, "# CPNOTE v1", 11u) != 0) {
        return false;
    }
    cp_note_t *tmp = (cp_note_t *)calloc(1u, sizeof(*tmp));
    if (!tmp) {
        return false;
    }
    int parsed_cursor = 0;

    size_t p = 0u;
    while (p < len) {
        size_t start = p;
        while (p < len && data[p] != '\n') {
            p++;
        }
        size_t line_len = p - start;
        if (line_len > 0u && data[start + line_len - 1u] == '\r') {
            line_len--;
        }
        if (p < len && data[p] == '\n') {
            p++;
        }
        const char *line = data + start;
        if (line_len >= 8u && strncmp(line, "@cursor ", 8u) == 0) {
            parsed_cursor = atoi(line + 8u);
        } else if (line_len >= 6u && strncmp(line, "@cell ", 6u) == 0) {
            if (tmp->count < CP_NOTE_MAX_CELLS) {
                int idx = tmp->count++;
                unescape_line(line + 6u, line_len - 6u, tmp->cells[idx].source,
                              sizeof(tmp->cells[idx].source));
            }
        } else if (line_len >= 5u && strncmp(line, "@out ", 5u) == 0 && tmp->count > 0) {
            cp_note_cell_t *c = &tmp->cells[tmp->count - 1];
            c->has_output = true;
            c->output_is_error = false;
            unescape_line(line + 5u, line_len - 5u, c->output, sizeof(c->output));
        } else if (line_len >= 5u && strncmp(line, "@err ", 5u) == 0 && tmp->count > 0) {
            cp_note_cell_t *c = &tmp->cells[tmp->count - 1];
            c->has_output = true;
            c->output_is_error = true;
            unescape_line(line + 5u, line_len - 5u, c->output, sizeof(c->output));
        }
    }
    if (tmp->count <= 0) {
        free(tmp);
        return false;
    }
    if (parsed_cursor < 0) {
        parsed_cursor = 0;
    }
    if (parsed_cursor >= tmp->count) {
        parsed_cursor = tmp->count - 1;
    }
    tmp->cursor = parsed_cursor;
    *n = *tmp;
    if (w) {
        w->note_cells = tmp->count;
        w->note_cursor = tmp->cursor;
    }
    free(tmp);
    return true;
}

bool cp_note_save_file(const cp_note_t *n, const char *path) {
    if (!n || !path || path[0] == '\0') {
        return false;
    }
    size_t cap = 16384u;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        return false;
    }
    size_t sz = cp_note_serialize(n, buf, cap);
    if (sz == 0u) {
        free(buf);
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(buf);
        return false;
    }
    size_t written = fwrite(buf, 1u, sz, fp);
    int rc = fclose(fp);
    free(buf);
    return (written == sz) && (rc == 0);
}

bool cp_note_load_file(cp_note_t *n, cp_world_t *w, const char *path) {
    if (!n || !path || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    size_t cap = 16384u;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t got = fread(buf, 1u, cap - 1u, fp);
    fclose(fp);
    buf[got] = '\0';
    bool ok = cp_note_deserialize(n, w, buf, got);
    free(buf);
    return ok;
}
