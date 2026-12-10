// mu_ttf: a small TrueType rasterizer (part of the mu suite; needs nothing
// of mu).
//
// Reads the 'glyf' outlines of a TrueType font kept in flash and turns one
// glyph into an 8-bit coverage bitmap. No hinting (meant for fonts without
// hinting instructions, such as Noto Sans JP). Only simple glyphs: composite
// ones come out empty. Only cmap format 4 (the Basic Multilingual Plane).
//
// The rasterizer follows Raph Levien's font-rs: each outline edge adds the
// change of coverage it makes to a float per pixel, and a running sum along
// each row then gives the coverage.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    uint32_t size;
    uint32_t cmap4, loca, glyf, hmtx;  // table offsets (cmap4: the format 4 subtable)
    uint16_t upem, num_glyphs, num_hmetrics, max_points;
    int16_t ascender, descender, line_gap;
    bool loca_long;
} mu_ttf_t;

typedef struct {
    uint32_t off, len;  // outline in 'glyf'; len 0: nothing to draw (a space)
    int w, h;           // bitmap size
    int left, top;      // bitmap's top-left from the pen position, y up
    int adv;            // pen advance, px
    float scale;        // px per font unit
} mu_ttf_glyph_t;

// false if the data is not a TrueType font this code can read.
bool mu_ttf_open(mu_ttf_t *f, const uint8_t *data, size_t size);
// Line height and the baseline's distance from the line top, as FreeType's
// size metrics give them (so text sits where it did with FreeType).
void mu_ttf_line_metrics(const mu_ttf_t *f, int px, int *line_h, int *base);
// Whether the font has cp (not just its "missing" box).
bool mu_ttf_has(const mu_ttf_t *f, uint32_t cp);
// Looks up cp at px pixels. A character the font lacks gets glyph 0 (the
// font's "missing" box), as with FreeType. false only for broken data.
bool mu_ttf_find(const mu_ttf_t *f, uint32_t cp, int px, mu_ttf_glyph_t *g);
// Draws g into out (g->h rows of g->w bytes, stride bytes apart). Runs on one
// task at a time (shared scratch memory). false if out of memory or the
// outline is broken.
bool mu_ttf_render(const mu_ttf_t *f, const mu_ttf_glyph_t *g, uint8_t *out, int stride);
