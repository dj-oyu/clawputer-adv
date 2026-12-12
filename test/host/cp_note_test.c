#include "cp_core.h"
#include "cp_note.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg));                    \
            g_fail++;                                                                              \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                                               \
    do {                                                                                           \
        int before = g_fail;                                                                       \
        fn();                                                                                      \
        if (g_fail == before) {                                                                    \
            printf("  [PASS] %s\n", #fn);                                                          \
            g_pass++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_starter_replay_and_f5_vs_shift_enter(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    /* Cell 0 is markdown heading -> not a code cell */
    CHECK(!cp_note_is_code_cell(&note.cells[0]), "cell 0 is markdown");
    CHECK(!cp_note_eval_cell(&note, &w, 0, false, NULL, NULL), "eval on text cell returns false");

    /* Cell 2 references `vref` defined in Cell 1 (Option A top-down replay) */
    cp_qjs_result_t r;
    CHECK(cp_note_eval_cell(&note, &w, 2, false, NULL, &r), "F5 on cell 2 succeeds via replay");
    CHECK(note.cells[2].has_output && !note.cells[2].output_is_error,
          "immutable => output recorded");
    CHECK(strcmp(note.cells[2].output, "1.65V") == 0, "cell 2 computed 1.65V from cell 1 vref");
    CHECK(note.cursor == 2 && w.note_cursor == 2, "F5 keeps both cursors on cell 2");
    CHECK(cp_note_move_cursor(&note, &w, -1), "move up after running a non-current cell");
    CHECK(note.cursor == 1 && w.note_cursor == 1, "cell selection stays in sync");
    CHECK(w.qjs == CP_QJS_NONE, "VM freed (0KB idle)");

    /* Shift+Enter on last cell evaluates AND appends a new blank cell */
    CHECK(cp_note_eval_cell(&note, &w, 2, true, NULL, &r), "Shift+Enter on last cell succeeds");
    CHECK(note.count == 4, "Shift+Enter appended cell 3");
    CHECK(note.cursor == 3, "cursor moved to new cell 3");
    CHECK(w.note_cells == 4 && w.note_cursor == 3, "cp_core synced with cp_note");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_edit_code_cell_and_exception_output(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    /* Edit cell 1 to change vref -> 5.0, then re-eval cell 2 */
    CHECK(cp_note_set_cell(&note, 1, "= const vref = 5.0; vref"), "edit cell 1");
    CHECK(cp_note_eval_cell(&note, &w, 2, false, NULL, NULL), "re-eval cell 2");
    CHECK(strcmp(note.cells[2].output, "2.50V") == 0, "cell 2 reflects edited cell 1");

    /* Add a cell that tries to write protected LCD pin 37 */
    int idx = cp_note_add_cell(&note, &w, "= gpio.set(37, 1)");
    CHECK(idx == 3, "added cell 3");
    CHECK(!cp_note_eval_cell(&note, &w, 3, false, NULL, NULL), "LCD pin 37 write fails");
    CHECK(note.cells[3].has_output && note.cells[3].output_is_error, "error output captured");
    CHECK(strstr(note.cells[3].output, "EACCES") != NULL, "EACCES recorded in => output");
    CHECK(w.pin_blocked_count == 1, "cp_core recorded blocked pin");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_export_text_includes_immutable_outputs(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    CHECK(cp_note_eval_cell(&note, &w, 1, false, NULL, NULL), "eval cell 1");
    char buf[1024];
    size_t n = cp_note_export_text(&note, buf, sizeof(buf));
    CHECK(n > 0u, "export produced text");
    CHECK(strstr(buf, "# Field Notes") != NULL, "markdown cell exported");
    CHECK(strstr(buf, "=> 3300") != NULL, "immutable => 3300 output exported");
    CHECK(cp_safety_ok(&w), "safety holds");
}

static void test_serialize_and_file_persistence_utf8(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    /* Set UTF-8 Japanese text + append + UTF-8-aware backspace */
    const char *jp = "# \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"; /* "# 日本語" */
    CHECK(cp_note_set_cell(&note, 0, jp), "set UTF-8 cell 0");
    CHECK(cp_note_append_text(&note, 0, "\xE3\x81\x82", 3u), "append UTF-8 'あ'");
    CHECK(cp_note_backspace(&note, 0), "UTF-8 backspace removes whole 'あ'");
    CHECK(strcmp(note.cells[0].source, jp) == 0, "cell 0 restored to '# 日本語'");

    CHECK(cp_note_eval_cell(&note, &w, 1, false, NULL, NULL), "eval cell 1 -> 3300");
    int err_idx = cp_note_add_cell(&note, &w, "= unknownVar + 1");
    CHECK(err_idx == 3, "add error cell");
    CHECK(!cp_note_eval_cell(&note, &w, 3, false, NULL, NULL), "error cell fails");

    const char *tmp_path = "cp_note_roundtrip_test.cpnote";
    CHECK(cp_note_save_file(&note, tmp_path), "save .cpnote file");

    cp_note_t loaded;
    cp_world_t w2;
    cp_init(&w2);
    cp_note_init(&loaded);
    CHECK(cp_note_load_file(&loaded, &w2, tmp_path), "load .cpnote file");
    remove(tmp_path);

    CHECK(loaded.count == 4 && loaded.cursor == 3, "count and cursor restored");
    CHECK(w2.note_cells == 4 && w2.note_cursor == 3, "cp_world synced on load");
    CHECK(strcmp(loaded.cells[0].source, jp) == 0, "UTF-8 Japanese cell 0 roundtripped");
    CHECK(loaded.cells[1].has_output && !loaded.cells[1].output_is_error &&
              strcmp(loaded.cells[1].output, "3300") == 0,
          "cell 1 immutable => 3300 restored");
    CHECK(loaded.cells[3].has_output && loaded.cells[3].output_is_error &&
              strstr(loaded.cells[3].output, "ReferenceError") != NULL,
          "cell 3 error output restored");
    CHECK(cp_safety_ok(&w2), "safety holds after load");
}

static void test_caret_preserves_utf8_lines_and_output(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open notebook");
    CHECK(cp_note_set_cell(&note, 0,
                           "\xE6\x97\xA5"
                           "A"),
          "load UTF-8 followed by ASCII");
    CHECK(cp_note_move_caret(&note, &w, -1, 0) && note.caret == 3, "move before A");
    CHECK(cp_note_insert_at_caret(&note, "\xE6\x9C\xAC", 3), "insert UTF-8 within a line");
    CHECK(cp_note_erase_at_caret(&note), "erase a whole UTF-8 character");
    CHECK(strcmp(note.cells[0].source, "\xE6\x97\xA5"
                                       "A") == 0,
          "original UTF-8 preserved");
    CHECK(cp_note_insert_at_caret(&note, "\n", 1), "split the line");
    CHECK(cp_note_move_caret(&note, &w, 0, -1) && note.caret == 0, "up keeps a character column");
    CHECK(cp_note_move_caret(&note, &w, 0, 1) && note.caret == 4, "down lands after newline");
    CHECK(cp_note_erase_at_caret(&note), "join both lines again");
    CHECK(strcmp(note.cells[0].source, "\xE6\x97\xA5"
                                       "A") == 0,
          "joined source");

    CHECK(cp_note_move_cursor(&note, &w, 1), "select code cell");
    CHECK(cp_note_set_cell(&note, 1, "= 1 + 2"), "prepare code source");
    CHECK(cp_note_eval_cell(&note, &w, 1, false, NULL, NULL), "run unedited code");
    CHECK(cp_note_erase_at_caret(&note) && cp_note_insert_at_caret(&note, "4", 1), "edit source");
    CHECK(note.cells[1].output_stale && strcmp(note.cells[1].output, "3") == 0,
          "editing marks the old result without replacing it");
    char serialized[1024];
    size_t size = cp_note_serialize(&note, serialized, sizeof(serialized));
    CHECK(cp_note_deserialize(&note, &w, serialized, size), "reload edited note");
    CHECK(note.cells[1].output_stale && strcmp(note.cells[1].output, "3") == 0,
          "the prior result is still marked after reopening");
    CHECK(cp_note_eval_cell(&note, &w, 1, false, NULL, NULL), "run edited code");
    CHECK(!note.cells[1].output_stale && strcmp(note.cells[1].output, "5") == 0,
          "only execution updates output and clears its previous-result label");
}

static void test_full_notebook_survives_replace_failure(void) {
    const char *path = "cp-note-full-test.cpnote";
    cp_note_t note;
    cp_note_t loaded;
    cp_note_init(&note);
    note.count = CP_NOTE_MAX_CELLS;
    note.cursor = CP_NOTE_MAX_CELLS - 1;
    for (int i = 0; i < note.count; i++) {
        cp_note_cell_t *cell = &note.cells[i];
        memset(cell->source, '\\', sizeof(cell->source) - 1);
        cell->source[sizeof(cell->source) - 1] = '\0';
        memset(cell->output, '\n', sizeof(cell->output) - 1);
        cell->output[sizeof(cell->output) - 1] = '\0';
        cell->has_output = true;
        cell->output_stale = true;
    }
    CHECK(cp_note_save_file(&note, path), "save a maximally escaped notebook across all cells");
    note.cells[0].source[0] = '#';
    CHECK(cp_note_save_file(&note, path), "replace an existing notebook");
    int count = note.count;
    note.count = 0;
    CHECK(!cp_note_save_file(&note, path), "refuse an invalid replacement");
    note.count = count;
    CHECK(cp_note_load_file(&loaded, NULL, path), "load the previous complete notebook");
    remove(path);
    CHECK(loaded.count == note.count && loaded.cursor == note.cursor, "last cell survived");
    for (int i = 0; i < note.count; i++) {
        CHECK(strcmp(loaded.cells[i].source, note.cells[i].source) == 0, "source roundtripped");
        CHECK(strcmp(loaded.cells[i].output, note.cells[i].output) == 0, "result roundtripped");
        CHECK(loaded.cells[i].output_stale, "previous-result flag roundtripped");
    }
    CHECK(!loaded.dirty && !loaded.save_failed, "reopened notebook starts saved");
}

int main(void) {
    printf("cp_note host tests (cell notebook + Option A replay):\n");
    RUN_TEST(test_starter_replay_and_f5_vs_shift_enter);
    RUN_TEST(test_edit_code_cell_and_exception_output);
    RUN_TEST(test_export_text_includes_immutable_outputs);
    RUN_TEST(test_serialize_and_file_persistence_utf8);
    RUN_TEST(test_caret_preserves_utf8_lines_and_output);
    RUN_TEST(test_full_notebook_survives_replace_failure);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
