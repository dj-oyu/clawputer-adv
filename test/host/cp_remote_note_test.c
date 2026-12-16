#include "cp_remote_note.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    static cp_remote_note_t n;
    assert(!cp_remote_note_key(&n, 1, false, false, 32));
    char source[CP_REMOTE_SOURCE_CAP];
    memset(source, 'x', sizeof(source) - 1);
    source[sizeof(source) - 1] = 0;
    cp_remote_note_begin(&n, source, true);
    assert(n.visible && n.watching && n.status == CP_REMOTE_RUNNING);
    assert(strcmp(n.source, source) == 0);
    cp_remote_note_log(&n, "GPIO6 0");
    cp_remote_note_log(&n, "GPIO6 1");
    assert(strstr(n.output, "GPIO6 0\nGPIO6 1\n"));
    assert(cp_remote_note_key(&n, 1, false, false, 32) && n.row == 1);
    assert(cp_remote_note_key(&n, 0, true, false, 32) && n.row == 0 && n.output_view);
    assert(cp_remote_note_key(&n, 0, false, true, 32) && !n.visible);
    cp_remote_note_finish(&n, true, "console log", "done");
    assert(n.status == CP_REMOTE_OK && !n.visible);
    assert(strstr(n.output, "console log\n=>\ndone\n"));

    cp_remote_note_begin(&n, "let 日本語 = 4;\nprint(日本語)", false);
    assert(n.visible && !n.watching && !n.output_view && !n.output_len);
    cp_remote_note_finish(&n, false, "", "SyntaxError");
    assert(n.status == CP_REMOTE_ERROR && strcmp(n.output, "ERR\nSyntaxError\n") == 0);
    char row[CP_REMOTE_ROW_CAP];
    const char *next = cp_remote_note_row("abc日本\n次", 5, row);
    assert(strcmp(row, "abc日") == 0);
    next = cp_remote_note_row(next, 5, row);
    assert(strcmp(row, "本") == 0);
    assert(!strcmp(next, "次"));
    assert(cp_remote_note_rows("abcdef\nghi", 3) == 3);

    cp_remote_note_begin(&n, "async", true);
    for (int i = 0; i < 600; i++) {
        char buf[24];
        snprintf(buf, sizeof(buf), "entry-%d", i);
        cp_remote_note_log(&n, buf);
    }
    assert(n.dropped && n.output_len < CP_REMOTE_OUTPUT_CAP);
    assert(!strstr(n.output, "entry-0\n") && strstr(n.output, "entry-599\n"));
    cp_remote_note_finish(&n, true, NULL, "");
    assert(strstr(n.output, "(no value)"));
    puts("USB Notes receipt tests passed");
    return 0;
}
