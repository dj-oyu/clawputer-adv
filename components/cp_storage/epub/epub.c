#include "epub.h"
#include "utf8.h"
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "miniz.h"
#else
#include <zlib.h>
#endif

enum {
    PATH_CAP = 320,
    ID_CAP = 128,
    TAG_CAP = 768,
    TITLE_CAP = 128,
    INPUT_SIZE = 1024,
    WINDOW_SIZE = 32768,
    ZIP_STORED = 0,
    ZIP_DEFLATE = 8,
    MAX_XML_BYTES = 16 * 1024 * 1024
};

typedef struct {
    uint32_t header, packed, size, crc;
    uint16_t method;
} member_t;

typedef struct {
    char data[TAG_CAP];
    char *name, *attrs;
    bool closing, empty;
} tag_t;

struct epub {
    FILE *file;
    uint32_t central, central_size;
    uint16_t members;
    char package[PATH_CAP], title[TITLE_CAP], chapter_title[TITLE_CAP];
    unsigned chapters;
    epub_result_t error;

    member_t member;
    uint32_t file_next, packed_left, produced, crc;
    size_t in_pos, in_end, out_pos, out_end, wrap;
    bool done;
#ifdef ESP_PLATFORM
    tinfl_decompressor inflate;
#else
    z_stream inflate;
    bool inflate_live;
#endif
    uint8_t input[INPUT_SIZE], window[WINDOW_SIZE];

    int pushed;
    bool body, emitted, at_line_start, space, newline;
    bool pre, pre_first, pending_literal;
    uint32_t pending;
    unsigned hidden;
};

static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }

static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static void fail(epub_t *book, epub_result_t why) {
    if (book->error == EPUB_OK)
        book->error = why;
}

static bool read_at(epub_t *book, uint32_t offset, void *out, size_t len) {
#if LONG_MAX < UINT32_MAX
    if (offset > LONG_MAX) {
        fail(book, EPUB_UNSUPPORTED);
        return false;
    }
#endif
    if (fseek(book->file, (long)offset, SEEK_SET) != 0) {
        fail(book, EPUB_IO);
        return false;
    }
    if (fread(out, 1, len, book->file) == len)
        return true;
    fail(book, ferror(book->file) ? EPUB_IO : EPUB_BAD);
    return false;
}

static bool zip_directory(epub_t *book) {
    if (fseek(book->file, 0, SEEK_END) != 0) {
        fail(book, EPUB_IO);
        return false;
    }
    long length = ftell(book->file);
    if (length < 22 || (unsigned long)length > UINT32_MAX)
        return false;
    uint32_t end = (uint32_t)length;
    uint32_t lowest = end > 65557 ? end - 65557 : 0;
    uint8_t block[256 + 3], record[22];
    // Search backwards in overlapping blocks so a ZIP comment need not fit in RAM.
    for (uint32_t top = end - 21; top > lowest;) {
        uint32_t start = top - lowest > 256 ? top - 256 : lowest;
        if (!read_at(book, start, block, top - start + 3))
            return false;
        for (uint32_t i = top - start; i-- > 0;) {
            if (le32(block + i) != 0x06054b50u)
                continue;
            uint32_t at = start + i;
            if (!read_at(book, at, record, sizeof(record)))
                return false;
            if (le16(record + 20) != end - at - 22)
                continue;
            if (le16(record + 4) || le16(record + 6) || le16(record + 8) != le16(record + 10) ||
                le16(record + 10) == UINT16_MAX || le32(record + 12) == UINT32_MAX ||
                le32(record + 16) == UINT32_MAX) {
                fail(book, EPUB_UNSUPPORTED);
                return false;
            }
            book->members = le16(record + 10);
            book->central_size = le32(record + 12);
            book->central = le32(record + 16);
            return book->members && book->central <= at && book->central_size <= at - book->central;
        }
        top = start;
    }
    return false;
}

static bool zip_find(epub_t *book, const char *name, member_t *found) {
    uint32_t offset = book->central, end = offset + book->central_size;
    size_t want = strlen(name);
    uint8_t header[46];
    char entry[PATH_CAP];
    for (unsigned i = 0; i < book->members; i++) {
        if (end - offset < sizeof(header) || !read_at(book, offset, header, sizeof(header)) ||
            le32(header) != 0x02014b50u)
            break;
        unsigned n = le16(header + 28);
        uint32_t span = sizeof(header) + n + le16(header + 30) + le16(header + 32);
        if (span > end - offset)
            break;
        if (n == want) {
            if (!read_at(book, offset + sizeof(header), entry, n))
                return false;
            if (memcmp(entry, name, n) == 0) {
                *found = (member_t){.header = le32(header + 42),
                                    .packed = le32(header + 20),
                                    .size = le32(header + 24),
                                    .crc = le32(header + 16),
                                    .method = le16(header + 10)};
                if ((le16(header + 8) & 0x41) || le16(header + 34) ||
                    (found->method != ZIP_STORED && found->method != ZIP_DEFLATE) ||
                    found->size > MAX_XML_BYTES) {
                    fail(book, EPUB_UNSUPPORTED);
                    return false;
                }
                return true;
            }
        }
        offset += span;
    }
    fail(book, EPUB_BAD);
    return false;
}

static bool zip_start(epub_t *book, member_t member) {
    uint8_t local[30];
    if (member.header > book->central || book->central - member.header < sizeof(local) ||
        !read_at(book, member.header, local, sizeof(local)) || le32(local) != 0x04034b50u ||
        le16(local + 8) != member.method || (le16(local + 6) & 0x41)) {
        fail(book, EPUB_BAD);
        return false;
    }
    unsigned header_len = sizeof(local) + le16(local + 26) + le16(local + 28);
    if (header_len > book->central - member.header ||
        member.packed > book->central - member.header - header_len ||
        (member.method == ZIP_STORED && member.packed != member.size)) {
        fail(book, EPUB_BAD);
        return false;
    }

#ifdef ESP_PLATFORM
    tinfl_init(&book->inflate);
#else
    if (book->inflate_live)
        inflateEnd(&book->inflate);
    book->inflate_live = false;
    if (member.method == ZIP_DEFLATE) {
        memset(&book->inflate, 0, sizeof(book->inflate));
        if (inflateInit2(&book->inflate, -MAX_WBITS) != Z_OK) {
            fail(book, EPUB_MEMORY);
            return false;
        }
        book->inflate_live = true;
    }
#endif
    book->member = member;
    book->file_next = member.header + header_len;
    book->packed_left = member.packed;
    book->produced = book->crc = 0;
    book->in_pos = book->in_end = book->out_pos = book->out_end = book->wrap = 0;
    book->pushed = -1;
    book->done = false;
    return true;
}

static bool zip_refill(epub_t *book) {
    while (!book->done && book->error == EPUB_OK) {
        if (book->in_pos == book->in_end && book->packed_left) {
            size_t n = book->packed_left < INPUT_SIZE ? book->packed_left : INPUT_SIZE;
            if (!read_at(book, book->file_next, book->input, n))
                return false;
            book->file_next += n;
            book->packed_left -= n;
            book->in_pos = 0;
            book->in_end = n;
        }
        size_t in = book->in_end - book->in_pos;
        size_t out = WINDOW_SIZE - book->wrap;
        uint8_t *data = book->window + book->wrap;
        if (book->member.method == ZIP_STORED) {
            out = in;
            memcpy(data, book->input + book->in_pos, out);
            book->done = !book->packed_left;
        } else {
#ifdef ESP_PLATFORM
            tinfl_status rc =
                tinfl_decompress(&book->inflate, book->input + book->in_pos, &in, book->window,
                                 data, &out, book->packed_left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            if (rc < TINFL_STATUS_DONE)
                return false;
            book->done = rc == TINFL_STATUS_DONE;
#else
            z_stream *stream = &book->inflate;
            stream->next_in = book->input + book->in_pos;
            stream->avail_in = in;
            stream->next_out = data;
            stream->avail_out = out;
            int rc = inflate(stream, Z_NO_FLUSH);
            in -= stream->avail_in;
            out -= stream->avail_out;
            if (rc != Z_OK && rc != Z_STREAM_END)
                return false;
            book->done = rc == Z_STREAM_END;
#endif
        }
        if (out > book->member.size - book->produced || (!in && !out && !book->done))
            return false;
        book->in_pos += in;
        book->produced += out;
#ifdef ESP_PLATFORM
        book->crc = mz_crc32(book->crc, data, out);
#else
        book->crc = crc32(book->crc, data, out);
#endif
        if (book->done && (book->produced != book->member.size || book->crc != book->member.crc ||
                           book->packed_left || book->in_pos != book->in_end))
            return false;
        book->out_pos = book->wrap;
        book->out_end = book->wrap + out;
        book->wrap = book->out_end == WINDOW_SIZE ? 0 : book->out_end;
        if (out)
            return true;
    }
    return book->error == EPUB_OK;
}

static int byte(epub_t *book) {
    if (book->pushed >= 0) {
        int c = book->pushed;
        book->pushed = -1;
        return c;
    }
    if (book->out_pos == book->out_end && !zip_refill(book))
        fail(book, EPUB_BAD);
    if (book->error != EPUB_OK || book->out_pos == book->out_end)
        return -1;
    return book->window[book->out_pos++];
}

static bool white(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static unsigned hex(int c) {
    if (c >= '0' && c <= '9')
        return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f')
        return 10u + (unsigned)(c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10u + (unsigned)(c - 'A');
    return 16;
}

unsigned epub_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 63));
        out[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | cp >> 18);
    out[1] = (char)(0x80 | (cp >> 12 & 63));
    out[2] = (char)(0x80 | (cp >> 6 & 63));
    out[3] = (char)(0x80 | (cp & 63));
    return 4;
}

static uint32_t entity(const char *name) {
    static const struct {
        const char *name;
        uint32_t cp;
    } named[] = {{"amp", '&'},      {"lt", '<'},       {"gt", '>'},       {"quot", '"'},
                 {"apos", '\''},    {"nbsp", 0xa0},    {"copy", 0xa9},    {"mdash", 0x2014},
                 {"ndash", 0x2013}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201c},
                 {"rdquo", 0x201d}, {"hellip", 0x2026}};
    if (*name != '#') {
        for (unsigned i = 0; i < sizeof(named) / sizeof(named[0]); i++)
            if (!strcmp(name, named[i].name))
                return named[i].cp;
        return 0;
    }
    name++;
    unsigned base = 10;
    if (*name == 'x' || *name == 'X') {
        base = 16;
        name++;
    }
    uint32_t cp = 0;
    for (; *name; name++) {
        unsigned digit = hex(*name);
        if (digit >= base || cp > 0x10ffff / base)
            return 0;
        cp = cp * base + digit;
    }
    return cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff) ? cp : 0;
}

static uint32_t text_scalar(epub_t *book, int c) {
    if (c == '&') {
        char name[20];
        unsigned n = 0;
        for (int next; (next = byte(book)) >= 0;) {
            if (next == ';') {
                name[n] = 0;
                uint32_t cp = entity(name);
                return cp ? cp : 0xfffd;
            }
            if (n == sizeof(name) - 1 || (!isalnum(next) && next != '#')) {
                book->pushed = next;
                break;
            }
            name[n++] = (char)next;
        }
        return '&';
    }
    if (c < 0x80)
        return (uint32_t)c;
    unsigned length = c < 0xc2 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : c <= 0xf4 ? 4 : 1;
    if (length == 1)
        return 0xfffd;
    char seq[4] = {(char)c};
    uint32_t cp = (uint32_t)c & (0x7fu >> length);
    for (unsigned i = 1; i < length; i++) {
        int next = byte(book);
        if (next < 0 || !utf8_is_cont((char)next)) {
            book->pushed = next;
            return 0xfffd;
        }
        seq[i] = (char)next;
        cp = (cp << 6) | ((unsigned)next & 63);
    }
    return utf8_valid(seq, length) ? cp : 0xfffd;
}

static void skip_until(epub_t *book, unsigned a, unsigned b, unsigned c) {
    unsigned tail = 0;
    unsigned mask = a ? 0xffffffu : 0xffffu;
    for (int next; (next = byte(book)) >= 0;) {
        tail = ((tail << 8) | (unsigned)next) & mask;
        if (tail == ((a << 16) | (b << 8) | c))
            return;
    }
    fail(book, EPUB_BAD);
}

// Called after '<'. Namespace prefixes are irrelevant to the OCF/OPF fields.
static bool read_tag(epub_t *book, tag_t *tag) {
    tag->name = tag->attrs = NULL;
    tag->closing = tag->empty = false;
    int c = byte(book);
    if (c == '!') {
        c = byte(book);
        if (c == '-') {
            if (byte(book) == '-')
                skip_until(book, '-', '-', '>');
            else
                fail(book, EPUB_BAD);
            return false;
        }
        if (c == '[') {
            skip_until(book, ']', ']', '>');
            return false;
        }
        // Skip declarations without expanding document-defined entities.
        unsigned depth = 0;
        int quote = 0;
        for (; c >= 0; c = byte(book)) {
            if (quote) {
                if (c == quote)
                    quote = 0;
            } else if (c == '"' || c == '\'')
                quote = c;
            else if (c == '[')
                depth++;
            else if (c == ']' && depth)
                depth--;
            else if (c == '>' && !depth)
                return false;
        }
        fail(book, EPUB_BAD);
        return false;
    }
    if (c == '?') {
        skip_until(book, 0, '?', '>');
        return false;
    }

    tag->closing = c == '/';
    if (tag->closing)
        c = byte(book);
    size_t n = 0;
    bool truncated = false;
    int quote = 0, last = 0;
    for (; c >= 0; c = byte(book)) {
        if (!quote && c == '>')
            break;
        if (quote == c)
            quote = 0;
        else if (!quote && (c == '"' || c == '\''))
            quote = c;
        if (!white(c))
            last = c;
        if (n + 1 < sizeof(tag->data))
            tag->data[n++] = (char)c;
        else
            truncated = true;
    }
    if (c < 0) {
        fail(book, EPUB_BAD);
        return false;
    }
    tag->data[n] = 0;
    tag->empty = last == '/';
    char *p = tag->data;
    while (white((unsigned char)*p))
        p++;
    tag->name = p;
    while (*p && !white((unsigned char)*p) && *p != '/') {
        if (*p == ':')
            tag->name = p + 1;
        p++;
    }
    if (!*tag->name)
        return false;
    if (*p)
        *p++ = 0;
    tag->attrs = truncated ? p + strlen(p) : p;
    return true;
}

static bool attribute(const tag_t *tag, const char *name, char *out, size_t cap) {
    const char *p = tag->attrs;
    size_t want = strlen(name);
    while (p && *p) {
        while (white((unsigned char)*p))
            p++;
        const char *key = p;
        while (*p && *p != '=' && !white((unsigned char)*p))
            p++;
        size_t key_len = p - key;
        while (white((unsigned char)*p))
            p++;
        if (*p != '=')
            return false;
        p++;
        while (white((unsigned char)*p))
            p++;
        char quote = *p;
        if (quote != '\'' && quote != '"')
            return false;
        const char *start = ++p;
        while (*p && *p != quote)
            p++;
        if (!*p)
            return false;
        const char *end = p++;
        if (key_len != want || memcmp(key, name, want))
            continue;
        size_t used = 0;
        while (start < end) {
            if (*start == '&') {
                const char *semi = memchr(start, ';', end - start);
                char label[20], encoded[4];
                if (!semi || (size_t)(semi - start) >= sizeof(label))
                    return false;
                memcpy(label, start + 1, semi - start - 1);
                label[semi - start - 1] = 0;
                uint32_t cp = entity(label);
                if (!cp)
                    return false;
                unsigned size = epub_encode(cp, encoded);
                if (size >= cap - used)
                    return false;
                memcpy(out + used, encoded, size);
                used += size;
                start = semi + 1;
            } else {
                if (used + 1 >= cap)
                    return false;
                out[used++] = *start++;
            }
        }
        if (!used)
            return false;
        out[used] = 0;
        return true;
    }
    return false;
}

static bool resolve(const char *base, const char *href, char out[PATH_CAP]) {
    // Only local ZIP paths are used. Decode percent escapes before checking
    // components so escaped traversal and escaped separators follow one rule.
    const char *slash = strrchr(base, '/');
    size_t used = slash ? (size_t)(slash - base + 1) : 0;
    memcpy(out, base, used);
    char relative[PATH_CAP];
    size_t n = 0;
    for (; *href && *href != '#' && *href != '?'; href++) {
        unsigned c = (unsigned char)*href;
        if (c == '%') {
            if (!href[1] || !href[2] || hex(href[1]) >= 16 || hex(href[2]) >= 16)
                return false;
            c = hex(href[1]) * 16 + hex(href[2]);
            href += 2;
        }
        if (c <= 0x1f || c == '\\' || c == ':' || n + 1 >= sizeof(relative))
            return false;
        relative[n++] = (char)c;
    }
    if (!n || relative[0] == '/')
        return false;
    relative[n] = 0;
    for (const char *p = relative; *p;) {
        const char *end = strchr(p, '/');
        if (!end)
            end = p + strlen(p);
        size_t size = end - p;
        if (size == 2 && p[0] == '.' && p[1] == '.') {
            if (!used)
                return false;
            used--;
            while (used && out[used - 1] != '/')
                used--;
        } else if (size && !(size == 1 && p[0] == '.')) {
            if (size + (bool)*end >= PATH_CAP - used)
                return false;
            memcpy(out + used, p, size);
            used += size;
            if (*end)
                out[used++] = '/';
        }
        p = *end ? end + 1 : end;
    }
    if (!used || out[used - 1] == '/')
        return false;
    out[used] = 0;
    return true;
}

static bool start_path(epub_t *book, const char *path) {
    member_t member;
    return zip_find(book, path, &member) && zip_start(book, member);
}

static bool package_location(epub_t *book) {
    if (!start_path(book, "META-INF/container.xml"))
        return false;
    tag_t tag;
    bool found = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag) || found || tag.closing ||
            strcmp(tag.name, "rootfile"))
            continue;
        char path[PATH_CAP];
        if (attribute(&tag, "full-path", path, sizeof(path)))
            found = resolve("", path, book->package);
    }
    return found && book->error == EPUB_OK;
}

static void read_title(epub_t *book, char *title, size_t capacity) {
    unsigned len = 0;
    bool space = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c == '<') {
            book->pushed = c;
            break;
        }
        uint32_t cp = text_scalar(book, c);
        if (cp <= ' ' || cp == 0xa0) {
            space = len > 0;
            continue;
        }
        char buf[4];
        unsigned n = epub_encode(cp, buf);
        if (len + n + space >= capacity)
            continue;
        if (space)
            title[len++] = ' ';
        space = false;
        memcpy(title + len, buf, n);
        len += n;
    }
    title[len] = 0;
}

static bool primary_item(const tag_t *tag) {
    char linear[8];
    return !tag->closing && !strcmp(tag->name, "itemref") &&
           !(attribute(tag, "linear", linear, sizeof(linear)) && !strcmp(linear, "no"));
}

static bool read_package(epub_t *book) {
    if (!start_path(book, book->package))
        return false;
    tag_t tag;
    bool spine = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag))
            continue;
        if (!strcmp(tag.name, "spine"))
            spine = !tag.closing && !tag.empty;
        else if (spine && primary_item(&tag))
            book->chapters++;
        else if (!tag.closing && !tag.empty && !book->title[0] && !strcmp(tag.name, "title"))
            read_title(book, book->title, sizeof(book->title));
    }
    return book->chapters && book->error == EPUB_OK;
}

epub_t *epub_open(FILE *file, epub_result_t *result) {
    epub_t *book = calloc(1, sizeof(*book));
    if (!book) {
        *result = EPUB_MEMORY;
        return NULL;
    }
    book->file = file;
    if (!zip_directory(book) || !package_location(book) || !read_package(book)) {
        *result = book->error == EPUB_OK ? EPUB_BAD : book->error;
        epub_close(book);
        return NULL;
    }
    *result = EPUB_OK;
    return book;
}

void epub_close(epub_t *book) {
#ifndef ESP_PLATFORM
    if (book && book->inflate_live)
        inflateEnd(&book->inflate);
#endif
    free(book);
}

const char *epub_title(const epub_t *book) { return book->title; }
const char *epub_chapter_title(const epub_t *book) { return book->chapter_title; }

unsigned epub_chapter_position(const epub_t *book) {
    size_t unread = book->out_end - book->out_pos + (book->pushed >= 0);
    uint32_t consumed = unread < book->produced ? book->produced - (uint32_t)unread : 0;
    return book->member.size ? (unsigned)(1000u * (uint64_t)consumed / book->member.size) : 0;
}

unsigned epub_chapter_count(const epub_t *book) { return book->chapters; }
epub_result_t epub_result(const epub_t *book) { return book->error; }

epub_result_t epub_seek_chapter(epub_t *book, unsigned chapter) {
    book->error = EPUB_OK;
    if (chapter >= book->chapters || !start_path(book, book->package))
        goto bad;
    tag_t tag;
    char id[ID_CAP];
    bool spine = false, found = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag))
            continue;
        if (!strcmp(tag.name, "spine"))
            spine = !tag.closing && !tag.empty;
        else if (spine && primary_item(&tag) && chapter-- == 0) {
            found = attribute(&tag, "idref", id, sizeof(id));
            break;
        }
    }
    if (!found || !start_path(book, book->package))
        goto bad;
    bool manifest = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag))
            continue;
        if (!strcmp(tag.name, "manifest"))
            manifest = !tag.closing && !tag.empty;
        if (!manifest || tag.closing || strcmp(tag.name, "item"))
            continue;
        char value[ID_CAP];
        if (!attribute(&tag, "id", value, sizeof(value)) || strcmp(value, id))
            continue;
        if (!attribute(&tag, "media-type", value, sizeof(value)) ||
            (strcmp(value, "application/xhtml+xml") && strcmp(value, "text/html"))) {
            fail(book, EPUB_UNSUPPORTED);
            return book->error;
        }
        char href[PATH_CAP], path[PATH_CAP];
        if (!attribute(&tag, "href", href, sizeof(href)) || !resolve(book->package, href, path) ||
            !start_path(book, path))
            goto bad;
        book->body = book->emitted = book->space = book->newline = false;
        book->chapter_title[0] = '\0';
        book->pre = book->pre_first = book->pending_literal = false;
        book->at_line_start = true;
        book->pending = 0;
        book->hidden = 0;
        return EPUB_OK;
    }
bad:
    fail(book, EPUB_BAD);
    return book->error;
}

static bool paragraph(const char *name) {
    static const char *const blocks[] = {"p",          "br", "div", "section", "article",
                                         "blockquote", "li", "tr",  "hr",      "h1",
                                         "h2",         "h3", "h4",  "h5",      "h6"};
    for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
        if (!strcmp(name, blocks[i]))
            return true;
    return false;
}

static uint32_t emit(epub_t *book, uint32_t cp, bool literal, bool *style) {
    book->emitted = true;
    book->at_line_start = cp == '\n';
    if (style)
        *style = literal;
    return cp;
}

uint32_t epub_next(epub_t *book, bool *literal) {
    if (literal)
        *literal = false;
    if (book->pending) {
        uint32_t cp = book->pending;
        book->pending = 0;
        return emit(book, cp, book->pending_literal, literal);
    }
    for (int c; (c = byte(book)) >= 0;) {
        uint32_t cp;
        if (c == '<') {
            tag_t tag;
            if (!read_tag(book, &tag))
                continue;
            if (!strcmp(tag.name, "body"))
                book->body = !tag.closing && !tag.empty;
            if (!book->body) {
                if (!book->emitted && !tag.closing && !tag.empty && !book->chapter_title[0] &&
                    !strcmp(tag.name, "title"))
                    read_title(book, book->chapter_title, sizeof(book->chapter_title));
                continue;
            }
            if (!strcmp(tag.name, "style") || !strcmp(tag.name, "script") ||
                !strcmp(tag.name, "svg") || !strcmp(tag.name, "rt") || !strcmp(tag.name, "rp")) {
                if (tag.closing) {
                    if (book->hidden)
                        book->hidden--;
                } else if (!tag.empty)
                    book->hidden++;
                continue;
            }
            if (book->hidden)
                continue;
            if (!strcmp(tag.name, "pre")) {
                if (book->emitted && !book->at_line_start)
                    book->newline = true;
                book->pre = book->pre_first = !tag.closing && !tag.empty;
                book->space = false;
                continue;
            }
            if (!book->pre || strcmp(tag.name, "br") || tag.closing) {
                if (!book->pre && paragraph(tag.name) && book->emitted && !book->at_line_start)
                    book->newline = true;
                continue;
            }
            // A line break element in a code block is literal, even on a blank line.
            book->pre_first = false;
            cp = '\n';
        } else {
            if (!book->body || book->hidden)
                continue;
            if (book->pre && c == '\r') {
                int after = byte(book);
                if (after != '\n')
                    book->pushed = after;
                c = '\n';
            }
            cp = text_scalar(book, c);
        }
        if (book->pre) {
            if (book->pre_first) {
                book->pre_first = false;
                if (cp == '\n')
                    continue; // XHTML's optional opening newline.
            }
            if (cp == '\r')
                cp = '\n';
            if (cp == 0xa0)
                cp = ' ';
            if (cp < ' ' && cp != '\n' && cp != '\t')
                continue;
        } else if (cp <= ' ' || cp == 0xa0) {
            book->space = book->emitted && !book->at_line_start;
            continue;
        }
        if (book->space || book->newline) {
            book->pending = cp;
            book->pending_literal = book->pre;
            cp = book->newline ? '\n' : ' ';
            book->space = book->newline = false;
            return emit(book, cp, false, literal);
        }
        return emit(book, cp, book->pre, literal);
    }
    return 0;
}
