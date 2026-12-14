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

static void test_explicit_cell_and_run_down(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    /* Cell 0 is markdown heading -> not a code cell */
    CHECK(!cp_note_is_code_cell(&note.cells[0]), "cell 0 is markdown");
    CHECK(!cp_note_eval_cell(&note, &w, 0, false, NULL, NULL), "eval on text cell returns false");

    cp_qjs_result_t r;
    CHECK(!cp_note_eval_cell(&note, &w, 2, false, NULL, &r) && strstr(r.error, "ReferenceError"),
          "no implicit execution of earlier cells");
    CHECK(!note.cells[1].has_output && !note.names[0], "unexecuted declarations hidden");
    CHECK(cp_note_eval_cell(&note, &w, 1, true, NULL, &r), "run from here");
    CHECK(!strcmp(note.cells[1].output, "3300") && !strcmp(note.cells[2].output, "1.65V"),
          "individual outputs");
    CHECK(note.count == 3 && note.cursor == 2 && w.note_cursor == 2, "stop at last code cell");
    CHECK(!strcmp(note.names, "vref "), "only user bindings");
    cp_note_reset_session(&note);
    CHECK(w.qjs == CP_QJS_NONE && !note.names[0], "session released");
}

static void test_edit_code_cell_and_exception_output(void) {
    cp_world_t w;
    cp_note_t note;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");

    /* Edit cell 1 to change vref -> 5.0, then re-eval cell 2 */
    CHECK(cp_note_set_cell(&note, 1, "= const vref = 5.0; vref"), "edit cell 1");
    CHECK(cp_note_eval_cell(&note, &w, 1, false, NULL, NULL), "execute definition");
    CHECK(cp_note_set_cell(&note, 1, "= throw 123"), "edit without running");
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
    cp_note_reset_session(&note);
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
    cp_note_reset_session(&note);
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
    cp_note_reset_session(&note);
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
    cp_note_reset_session(&note);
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
    cp_note_init(&loaded);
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

static void test_session_and_error_stop(void) {
    cp_world_t w;
    cp_note_t note;
    cp_qjs_result_t r;
    cp_init(&w);
    cp_note_init(&note);
    CHECK(cp_apply(&w, (cp_event_t){CP_EV_OPEN_NOTE, 0, 0}), "open note");
    cp_note_set_cell(
        &note, 0,
        "= let x=0; function inc(){let local=1;return x+=local}; var y=4; print('first')");
    cp_note_set_cell(&note, 1, "# skip");
    cp_note_set_cell(&note, 2, "= print(inc())");
    cp_note_add_cell(&note, &w,
                     "= Promise.resolve().then(()=>x=99);throw Error('stop');const later=9");
    cp_note_add_cell(&note, &w, "= x");
    CHECK(!cp_note_eval_cell(&note, &w, 0, true, NULL, &r), "error halts sequence");
    CHECK(note.cursor == 3 && w.note_cursor == 3 && r.failed_cell == 3, "error location");
    CHECK(!note.cells[1].has_output && !note.cells[4].has_output, "skip text and stop before next");
    CHECK(!strcmp(note.cells[0].output, "first") && !strcmp(note.cells[2].output, "1"),
          "stdout isolated");
    CHECK(strstr(note.names, "x ") && strstr(note.names, "inc() ") && strstr(note.names, "y ") &&
              !strstr(note.names, "local") && !strstr(note.names, "later"),
          "initialized global bindings only");
    CHECK(cp_note_eval_cell(&note, &w, 2, false, NULL, &r) && !strcmp(note.cells[2].output, "2"),
          "state survives errors without replay or queued work");
    cp_note_set_cell(&note, 2, "= var z=()=>42; y=inc; z()");
    CHECK(cp_note_eval_cell(&note, &w, 2, false, NULL, &r) && strstr(note.names, "y() ") &&
              strstr(note.names, "z() "),
          "function types follow live values");
    cp_note_next_name(&note);
    CHECK(note.name_offset == 1 && !strstr(note.names, "x "), "scroll to next binding");
    cp_note_reset_session(&note);
    CHECK(!cp_note_eval_cell(&note, &w, 4, false, NULL, &r) && strstr(r.error, "ReferenceError"),
          "fresh scope");
    cp_note_reset_session(&note);
}

static void test_highlight(void) {
    uint8_t ink[CP_NOTE_MAX_SOURCE];
    const char *js = "esp.info(); gpio.waitEdge(1); ledc.fade(); adc.readMv(); esp.inof(); "
                     "'gpio.get()'; // sleep";
    cp_note_highlight(js, true, ink);
    CHECK(ink[0] == CP_INK_API && ink[strstr(js, "waitEdge") - js] == CP_INK_API &&
              ink[strstr(js, "fade") - js] == CP_INK_API &&
              ink[strstr(js, "readMv") - js] == CP_INK_API,
          "API methods");
    CHECK(!ink[strstr(js, "inof") - js] && !ink[strstr(js, "get") - js] &&
              !ink[strstr(js, "sleep") - js],
          "skip typo/string/comment");
    const char *json = "{\n \"key\": [true, null, -1.2e-4,\"ok\\\"!\",{}]}";
    cp_note_highlight(json, false, ink);
    CHECK(ink[4] == CP_INK_KEY && ink[strstr(json, "true") - json] == CP_INK_LITERAL &&
              ink[strstr(json, "ok") - json] == CP_INK_STRING,
          "JSON tokens");
    const char *bad[] = {"[0,]", "{\"x\":01}", "\"\\u123\"", "[true] !", "{unquoted:1}", "[1e]"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        cp_note_highlight(bad[i], false, ink);
        for (size_t j = 0; j < strlen(bad[i]); j++)
            CHECK(!ink[j], "invalid JSON uncolored");
    }
    cp_note_highlight("print({\"a\":1})", true, ink);
    CHECK(ink[0] == CP_INK_API && ink[8] == CP_INK_KEY, "inline JSON");
}

int main(void) {
    printf("cp_note host tests (explicit notebook execution):\n");
    RUN_TEST(test_highlight);
    RUN_TEST(test_session_and_error_stop);
    RUN_TEST(test_explicit_cell_and_run_down);
    RUN_TEST(test_edit_code_cell_and_exception_output);
    RUN_TEST(test_export_text_includes_immutable_outputs);
    RUN_TEST(test_serialize_and_file_persistence_utf8);
    RUN_TEST(test_caret_preserves_utf8_lines_and_output);
    RUN_TEST(test_full_notebook_survives_replace_failure);
    printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
