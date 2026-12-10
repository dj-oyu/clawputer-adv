#include "cp_note.h"

#include <stdio.h>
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
