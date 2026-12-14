#pragma once

#include "cp_core.h"
#include "cp_qjs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_NOTE_MAX_CELLS CP_MAX_NOTE_CELLS
#define CP_NOTE_MAX_SOURCE 256u
#define CP_NOTE_MAX_OUTPUT 256u

typedef struct {
    char source[CP_NOTE_MAX_SOURCE];
    char output[CP_NOTE_MAX_OUTPUT];
    bool has_output;
    bool output_is_error;
    bool output_stale;
    uint32_t last_elapsed_ms;
} cp_note_cell_t;

typedef struct {
    cp_note_cell_t cells[CP_NOTE_MAX_CELLS];
    int count;
    int cursor;
    uint16_t caret; /* UTF-8 byte offset in the selected cell's source. */
    bool dirty;
    bool save_failed;
    /* Transient. Only the original editor owns the VM, never UI snapshots. */
    cp_qjs_session_t *session;
    char names[CP_NOTE_MAX_SOURCE + 8];
    uint16_t name_offset;
} cp_note_t;

enum { CP_INK_PLAIN, CP_INK_API, CP_INK_KEY, CP_INK_STRING, CP_INK_LITERAL, CP_INK_JSON };
/* Byte-indexed colors for a cell body or an output line. */
void cp_note_highlight(const char *text, bool code, uint8_t ink[CP_NOTE_MAX_SOURCE]);

void cp_note_init(cp_note_t *n);
bool cp_note_is_code_cell(const cp_note_cell_t *cell);
const char *cp_note_code_body(const cp_note_cell_t *cell);

int cp_note_add_cell(cp_note_t *n, cp_world_t *w, const char *source);
bool cp_note_set_cell(cp_note_t *n, int idx, const char *source);
bool cp_note_append_text(cp_note_t *n, int idx, const char *utf8, size_t len);
bool cp_note_backspace(cp_note_t *n, int idx);
bool cp_note_move_cursor(cp_note_t *n, cp_world_t *w, int delta);
bool cp_note_move_caret(cp_note_t *n, cp_world_t *w, int columns, int rows);
bool cp_note_caret_line_edge(cp_note_t *n, bool end);
bool cp_note_insert_at_caret(cp_note_t *n, const char *utf8, size_t len);
bool cp_note_erase_at_caret(cp_note_t *n);

/* Initialize before loading. Close before discarding or reinitializing a note.
 * The world and HAL options' user data must outlive the session. */
void cp_note_next_name(cp_note_t *n);
void cp_note_reset_session(cp_note_t *n);
bool cp_note_eval_cell(cp_note_t *n, cp_world_t *w, int target_idx, bool run_down,
                       const cp_qjs_opts_t *opts, cp_qjs_result_t *out_res);

/* Format notebook (source + immutable => outputs) for AI sharing (Ctrl+A). */
size_t cp_note_export_text(const cp_note_t *n, char *buf, size_t buf_size);

/* Lossless UTF-8 notebook serialization (.cpnote v1) and POSIX file persistence
 * (works on host temp files and ESP32-S3 LittleFS /lfs/notes/<name>.cpnote). */
size_t cp_note_serialize(const cp_note_t *n, char *buf, size_t buf_size);
bool cp_note_deserialize(cp_note_t *n, cp_world_t *w, const char *data, size_t len);
bool cp_note_save_file(const cp_note_t *n, const char *path);
bool cp_note_load_file(cp_note_t *n, cp_world_t *w, const char *path);

#ifdef __cplusplus
}
#endif
