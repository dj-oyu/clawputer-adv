#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct epub epub_t;

typedef enum { EPUB_OK, EPUB_BAD, EPUB_UNSUPPORTED, EPUB_MEMORY, EPUB_IO } epub_result_t;

// The caller owns the open, seekable file throughout the reader's lifetime.
epub_t *epub_open(FILE *file, epub_result_t *result);
void epub_close(epub_t *book);
const char *epub_title(const epub_t *book);
const char *epub_chapter_title(const epub_t *book);
// Fraction of the active XHTML member consumed, from 0 to 1000.
unsigned epub_chapter_position(const epub_t *book);
unsigned epub_chapter_count(const epub_t *book);
epub_result_t epub_seek_chapter(epub_t *book, unsigned chapter);
// Returns a Unicode scalar, newline, or zero at EOF. The optional output
// distinguishes literal code whitespace from reflowable prose.
uint32_t epub_next(epub_t *book, bool *literal);
epub_result_t epub_result(const epub_t *book);
unsigned epub_encode(uint32_t cp, char out[4]);
