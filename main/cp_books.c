#include "cp_books.h"
#include "cp_music.h"

#include "cp_storage.h"
#include "epub.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "utf8.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef CONFIG_CLAWPUTER_QEMU
#define MEDIA_ROOT CP_STORAGE_BASE_PATH
#else
#define MEDIA_ROOT CP_STORAGE_SD_PATH
#endif

enum { BOOK_PATH_CAP = 512, BOOK_LINE_PIXELS = 194, BOOK_FOLDER_DEPTH = 16 };
enum { BOOKMARK_VERSION = 1, BOOKMARK_COUNT = 8, BOOKMARK_IDLE_MS = 5000 };

typedef struct {
    uint64_t key;
    uint32_t chapter;
    uint32_t chapter_page;
    uint32_t page;
    uint32_t total;
} book_position_t;

typedef struct {
    uint32_t version;
    uint32_t count;
    book_position_t entries[BOOKMARK_COUNT];
} book_positions_t;

static cp_ui_books_t view;
static const char *root;
static bool mounted;
static char folder[BOOK_PATH_CAP];
static char selected_path[BOOK_PATH_CAP];
static unsigned selected;
static unsigned depth;
static unsigned parent_selection[BOOK_FOLDER_DEPTH];
static unsigned item_count;
static bool selected_folder;
static bool selected_sd_entry;
static bool folder_read;
static FILE *book_file;
static epub_t *book;
static unsigned chapter_page;
static unsigned page_number;
static uint32_t pending;
static bool pending_code;
static book_positions_t positions;
static book_position_t current_position;
static uint64_t bookmark_key;
static uint64_t save_position_at;

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t size) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; i++) {
        hash = (hash ^ bytes[i]) * UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t book_key(FILE *file, const char *path) {
    struct stat info;
    if (stat(path, &info) != 0 || info.st_size <= 0 || (uintmax_t)info.st_size > LONG_MAX) {
        return 0;
    }
    long size = (long)info.st_size;
    uint64_t hash = hash_bytes(UINT64_C(14695981039346656037), path, strlen(path));
    hash = hash_bytes(hash, &size, sizeof(size));
    hash = hash_bytes(hash, &info.st_mtime, sizeof(info.st_mtime));

    // Sample both ends, including the ZIP directory near EOF, without reading the whole EPUB.
    uint8_t sample[256];
    size_t length = size < (long)sizeof(sample) ? (size_t)size : sizeof(sample);
    if (fseek(file, 0, SEEK_SET) != 0 || fread(sample, 1, length, file) != length) {
        clearerr(file);
        return 0;
    }
    hash = hash_bytes(hash, sample, length);
    if (size > (long)length) {
        if (fseek(file, -(long)length, SEEK_END) != 0 || fread(sample, 1, length, file) != length) {
            clearerr(file);
            return 0;
        }
        hash = hash_bytes(hash, sample, length);
    }
    return hash;
}

static unsigned position_index(uint64_t key) {
    for (unsigned i = 0; i < positions.count; i++) {
        if (positions.entries[i].key == key) {
            return i;
        }
    }
    return positions.count;
}

static void load_positions(void) {
    positions = (book_positions_t){.version = BOOKMARK_VERSION};
    nvs_handle_t handle;
    if (nvs_open("cp_books", NVS_READONLY, &handle) == ESP_OK) {
        size_t size = sizeof(positions);
        if (nvs_get_blob(handle, "positions", &positions, &size) != ESP_OK ||
            size != sizeof(positions) || positions.version != BOOKMARK_VERSION ||
            positions.count > BOOKMARK_COUNT) {
            positions = (book_positions_t){.version = BOOKMARK_VERSION};
        }
        nvs_close(handle);
    }
}

static bool save_position(void) {
    book_positions_t next = positions;
    unsigned index = position_index(current_position.key);
    if (index == next.count) {
        if (next.count < BOOKMARK_COUNT) {
            next.count++;
        } else {
            index--;
        }
    }
    memmove(next.entries + 1, next.entries, index * sizeof(next.entries[0]));
    next.entries[0] = current_position;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("cp_books", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "positions", &next, sizeof(next));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        return false;
    }
    positions = next;
    save_position_at = 0;
    return true;
}

void cp_books_poll(uint64_t now_ms) {
    if (save_position_at && now_ms >= save_position_at && !save_position()) {
        save_position_at = now_ms + 3u * BOOKMARK_IDLE_MS;
    }
}

static void remember_position(void) {
    if (!bookmark_key) {
        return;
    }
    unsigned index = position_index(bookmark_key);
    const book_position_t *stored = index < positions.count ? &positions.entries[index] : NULL;
    if ((!stored && view.page == 1) ||
        (stored && stored->chapter == view.chapter && stored->chapter_page == chapter_page &&
         stored->page == view.page && stored->total == view.total)) {
        save_position_at = 0;
        return;
    }
    current_position =
        (book_position_t){bookmark_key, view.chapter, chapter_page, view.page, view.total};
    save_position_at = (uint64_t)esp_timer_get_time() / 1000u + BOOKMARK_IDLE_MS;
}

static void copy_text(char *out, size_t size, const char *text) {
    size_t length = strnlen(text, size - 1);
    while (length && utf8_is_cont(text[length])) {
        length--;
    }
    memcpy(out, text, length);
    out[length] = '\0';
}

static void show_status(const char *status) {
    copy_text(view.status, sizeof(view.status), status);
    cp_ui_sync_books(&view);
}

static void show_error(const char *status) {
    show_status(status);
    cp_ui_notify(CP_NOTIFY_ERR, status);
}

static bool is_book(const char *name) {
    const char *extension = strrchr(name, '.');
    return extension && strcasecmp(extension, ".epub") == 0;
}

static bool is_note(const char *name) {
    const char *extension = strrchr(name, '.');
    return extension && strcasecmp(extension, ".cpnote") == 0;
}

static void shelf_add(const char *label, const char *path, bool directory, bool sd_entry,
                      unsigned first) {
    unsigned index = item_count++;
    if (index == selected) {
        copy_text(selected_path, sizeof(selected_path), path);
        selected_folder = directory;
        selected_sd_entry = sd_entry;
    }
    if (index >= first && view.rows < CP_BOOK_SHELF_ROWS) {
        view.folders[view.rows] = directory;
        copy_text(view.lines[view.rows], sizeof(view.lines[view.rows]), label);
        view.rows++;
    }
}

static void shelf_refresh_to(const char *target) {
    bool music = view.music;
    bool notes = view.notes;
    bool local_notes = notes && !mounted;
    view = (cp_ui_books_t){.shelf = true, .music = music, .notes = notes};
    const char *relative = folder + strlen(root);
    copy_text(view.title, sizeof(view.title),
              relative[0] ? relative + 1
              : notes     ? (local_notes ? "NOTES / DEVICE" : "NOTES / SD CARD")
              : music     ? "MUSIC"
                          : "BOOKS");
    selected_path[0] = '\0';
    selected_sd_entry = false;
    folder_read = false;
    item_count = 0;
    unsigned first = selected / CP_BOOK_SHELF_ROWS * CP_BOOK_SHELF_ROWS;
    DIR *dir = opendir(folder);
    if (!dir) {
        show_error(errno == ENOENT ? "MEDIA FOLDER NOT FOUND" : "CANNOT READ FOLDER");
        return;
    }
    folder_read = true;
    bool has_default = false;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        if (entry->d_name[0] == '.' || strpbrk(entry->d_name, "/\\")) {
            continue;
        }
        char path[BOOK_PATH_CAP];
        int length = snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        if (length < 0 || (size_t)length >= sizeof(path)) {
            continue;
        }
        bool directory = entry->d_type == DT_DIR;
        bool file = entry->d_type == DT_REG;
        if (entry->d_type == DT_UNKNOWN) {
            struct stat info;
            if (stat(path, &info) != 0) {
                continue;
            }
            directory = S_ISDIR(info.st_mode);
            file = S_ISREG(info.st_mode);
        }
        if ((!directory || local_notes) && !(file && (notes   ? is_note(entry->d_name)
                                                      : music ? cp_music_extension(entry->d_name)
                                                              : is_book(entry->d_name)))) {
            continue;
        }
        has_default |= local_notes && strcmp(entry->d_name, "default.cpnote") == 0;
        unsigned index = item_count;
        if (target && strcmp(path, target) == 0) {
            selected = index;
            if (index < first || index >= first + CP_BOOK_SHELF_ROWS) {
                closedir(dir);
                shelf_refresh_to(NULL);
                return;
            }
        }
        const char *label = entry->d_name;
        char stem[CP_BOOK_LINE_CAP];
        if (notes && !directory) {
            size_t length = (size_t)(strrchr(entry->d_name, '.') - entry->d_name);
            length = length < sizeof(stem) ? length : sizeof(stem) - 1;
            while (length && utf8_is_cont(entry->d_name[length])) {
                length--;
            }
            memcpy(stem, entry->d_name, length);
            stem[length] = '\0';
            label = stem;
        }
        shelf_add(label, path, directory, false, first);
    }
    closedir(dir);
    if (local_notes) {
        if (!has_default) {
            shelf_add("default", CP_STORAGE_NOTES_DIR "/default.cpnote", false, false, first);
        }
        shelf_add("SD CARD", MEDIA_ROOT, true, true, first);
    }
    if (selected >= item_count && selected) {
        selected = 0;
        shelf_refresh_to(NULL);
        return;
    }
    view.selected_row = selected - first;
    show_status(item_count ? "ENTER:OPEN  ESC:BACK"
                : notes    ? "NO .CPNOTE FILES"
                : music    ? "NO MP3 FILES"
                           : "NO EPUB FILES");
}

static void shelf_refresh(void) { shelf_refresh_to(NULL); }

void cp_media_follow_track(const char *previous, const char *path) {
    // Leave the cursor alone when the listener has already browsed elsewhere.
    if (view.shelf && view.music && strcmp(previous, selected_path) == 0) {
        shelf_refresh_to(path);
    }
}

static void close_reader(void) {
    if (save_position_at && !save_position()) {
        cp_ui_notify(CP_NOTIFY_WARN, "BOOKMARK SAVE FAILED");
    }
    bookmark_key = save_position_at = 0;
    if (book) {
        epub_close(book);
        book = NULL;
    }
    if (book_file) {
        fclose(book_file);
        book_file = NULL;
    }
}

bool cp_books_visible(void) { return view.shelf || view.reading; }

const cp_ui_books_t *cp_books_state(void) { return &view; }

void cp_books_leave_reader(void) {
    if (view.reading) {
        close_reader();
        shelf_refresh();
    }
}

void cp_books_close(void) {
    close_reader();
    if (mounted) {
        cp_storage_unmount_sd();
        mounted = false;
    }
    view = (cp_ui_books_t){0};
    cp_ui_sync_books(&view);
}

static void open_shelf(bool music) {
    cp_books_close();
    root = music ? MEDIA_ROOT "/music" : MEDIA_ROOT "/books";
    memcpy(folder, root, strlen(root) + 1);
    selected = 0;
    depth = 0;
    item_count = 0;
    selected_path[0] = '\0';
    view = (cp_ui_books_t){.shelf = true, .music = music};
    if (cp_storage_mount_sd() != ESP_OK) {
        copy_text(view.title, sizeof(view.title), music ? "MUSIC" : "BOOKS");
        show_error("SD CARD UNAVAILABLE");
        return;
    }
    mounted = true;
    shelf_refresh();
}

void cp_books_open_shelf(void) { open_shelf(false); }

void cp_media_open_music(void) { open_shelf(true); }

void cp_media_open_notes(void) {
    cp_books_close();
    root = CP_STORAGE_NOTES_DIR;
    copy_text(folder, sizeof(folder), root);
    selected = depth = 0;
    view.notes = true;
    shelf_refresh();
}

bool cp_media_open_notes_sd(void) {
    if (!view.shelf || !view.notes || mounted) {
        return false;
    }
    if (cp_storage_mount_sd() != ESP_OK) {
        show_error("SD CARD UNAVAILABLE");
        return false;
    }
    mounted = true;
    root = MEDIA_ROOT;
    copy_text(folder, sizeof(folder), root);
    selected = depth = 0;
    shelf_refresh();
    return folder_read;
}

bool cp_media_notes_on_sd(void) { return view.notes && mounted; }

bool cp_media_note_editor(void) { return view.notes && !view.shelf; }

void cp_media_leave_note(void) {
    if (cp_media_note_editor()) {
        shelf_refresh();
    }
}

static bool seek_chapter(unsigned chapter) {
    pending = 0;
    if (epub_seek_chapter(book, chapter) != EPUB_OK) {
        return false;
    }
    view.chapter = chapter + 1;
    chapter_page = 0;
    return true;
}

static bool read_page(void) {
    memset(view.lines, 0, sizeof(view.lines));
    view.code_lines = 0;
    unsigned row = 0;
    size_t used = 0;
    unsigned pixels = 0;
    while (row < CP_BOOK_TEXT_ROWS) {
        if (!pending) {
            pending = epub_next(book, &pending_code);
        }
        if (!pending) {
            break;
        }
        if (pending == '\n') {
            pending = 0;
            row++;
            used = 0;
            pixels = 0;
            continue;
        }
        bool code = pending_code;
        uint32_t scalar = pending == '\t' ? ' ' : pending;
        unsigned width = scalar < 128 ? 7 : 12;
        char bytes[4];
        unsigned count = epub_encode(scalar, bytes);
        if (pixels + width > BOOK_LINE_PIXELS || used + count >= sizeof(view.lines[0])) {
            if (!code && scalar == ' ') {
                pending = 0;
            }
            row++;
            used = 0;
            pixels = 0;
            continue;
        }
        memcpy(view.lines[row] + used, bytes, count);
        used += count;
        pixels += width;
        if (code) {
            view.code_lines |= (uint8_t)(1u << row);
        }
        pending = 0;
    }
    if (!pending && row == CP_BOOK_TEXT_ROWS) {
        pending = epub_next(book, &pending_code);
    }
    view.rows = row + (used != 0);
    return epub_result(book) == EPUB_OK;
}

static void publish_page(void) {
    view.page = page_number;
    if (!pending && view.chapter == view.chapters) {
        view.total = page_number;
    }
    const char *title = epub_chapter_title(book);
    if (title[0] && strcmp(title, epub_title(book)) != 0) {
        copy_text(view.chapter_title, sizeof(view.chapter_title), title);
    } else {
        snprintf(view.chapter_title, sizeof(view.chapter_title), "CHAPTER %u", view.chapter);
    }
    if (view.total) {
        view.progress = (unsigned)(100u * (uint64_t)view.page / view.total);
    } else {
        // Approximate using equally weighted spine items until the exact page count is known.
        uint64_t position = (uint64_t)(view.chapter - 1u) * 1000u + epub_chapter_position(book);
        unsigned estimate = (unsigned)(position / (10u * (uint64_t)view.chapters));
        view.progress = estimate < 1 ? 1 : estimate > 99 ? 99 : estimate;
    }
    remember_position();
    show_status(view.rows ? "LEFT/RIGHT:PAGE  ESC:BACK" : "EMPTY CHAPTER");
}

static bool read_to_page(unsigned chapter, unsigned target_page, bool last_page) {
    if (!seek_chapter(chapter) || !read_page()) {
        return false;
    }
    while (pending && (last_page || chapter_page < target_page)) {
        if (++chapter_page % 8u == 0) {
            vTaskDelay(1);
        }
        if (!read_page()) {
            return false;
        }
    }
    return last_page || chapter_page == target_page;
}

static bool resume_position(void) {
    unsigned index = position_index(bookmark_key);
    if (!bookmark_key || index == positions.count) {
        return false;
    }
    const book_position_t *position = &positions.entries[index];
    if (!position->chapter || position->chapter > view.chapters ||
        position->page < position->chapter || position->chapter_page >= position->page ||
        (position->total && position->total < position->page) ||
        !read_to_page(position->chapter - 1u, position->chapter_page, false)) {
        return false;
    }
    page_number = position->page;
    view.total = position->total;
    return true;
}

static bool open_reader(cp_world_t *world) {
    const cp_event_t enter = {CP_EV_OPEN_EPUB, 0, 0};
    if (!cp_can(world, enter)) {
        show_error("READER MEMORY BUSY");
        return false;
    }
    book_file = fopen(selected_path, "rb");
    if (!book_file) {
        show_error("CANNOT OPEN BOOK");
        return false;
    }
    bookmark_key = book_key(book_file, selected_path);
    epub_result_t result;
    book = epub_open(book_file, &result);
    if (!book) {
        close_reader();
        show_error(result == EPUB_MEMORY ? "READER MEMORY BUSY" : "CANNOT READ EPUB");
        return false;
    }
    view = (cp_ui_books_t){.reading = true, .chapters = epub_chapter_count(book)};
    const char *title = epub_title(book);
    copy_text(view.title, sizeof(view.title), title[0] ? title : strrchr(selected_path, '/') + 1);
    page_number = 1;
    load_positions();
    bool resumed = resume_position();
    if ((!resumed && !read_to_page(0, 0, false)) || !cp_apply(world, enter)) {
        close_reader();
        shelf_refresh();
        show_error("CANNOT READ EPUB");
        return false;
    }
    publish_page();
    if (resumed && page_number > 1) {
        cp_ui_notify(CP_NOTIFY_INFO, "BOOKMARK RESTORED");
    }
    return true;
}

static bool advance_page(bool forward) {
    if (forward) {
        if (pending) {
            chapter_page++;
        } else if (!seek_chapter(view.chapter)) {
            return false;
        }
        if (!read_page()) {
            return false;
        }
        page_number++;
    } else {
        unsigned target_chapter = view.chapter - 1;
        bool previous_chapter = chapter_page == 0;
        unsigned target_page = previous_chapter ? 0 : chapter_page - 1;
        if (previous_chapter) {
            target_chapter--;
        }
        if (!read_to_page(target_chapter, target_page, previous_chapter)) {
            return false;
        }
        page_number--;
    }
    return true;
}

static bool turn_page(cp_world_t *world, bool forward) {
    if (forward ? !pending && view.chapter == view.chapters : page_number == 1) {
        return true;
    }
    unsigned chapter = view.chapter - 1;
    unsigned index = chapter_page;
    if (advance_page(forward)) {
        publish_page();
        return true;
    }

    /* A failed seek or decode mutates the streaming reader. Reopen the last visible page. */
    if (!read_to_page(chapter, index, false) &&
        cp_apply(world, (cp_event_t){CP_EV_GO_BACK, 0, 0})) {
        cp_books_leave_reader();
    }
    show_error("CANNOT READ TARGET PAGE");
    return false;
}

bool cp_books_key(cp_world_t *world, cp_key_t key,
                  bool (*open_note)(cp_world_t *, const char *, bool)) {
    if (view.reading) {
        if (key == CP_KEY_BACK && cp_apply(world, (cp_event_t){CP_EV_GO_BACK, 0, 0})) {
            cp_books_leave_reader();
            return true;
        }
        return (key == CP_KEY_LEFT || key == CP_KEY_RIGHT || key == CP_KEY_ENTER) &&
               turn_page(world, key != CP_KEY_LEFT);
    }
    if (key == CP_KEY_BACK || key == CP_KEY_LEFT) {
        if (strcmp(folder, root) == 0) {
            if (view.notes && mounted) {
                cp_media_open_notes();
            } else {
                cp_books_close();
            }
        } else {
            *strrchr(folder, '/') = '\0';
            selected = parent_selection[--depth];
            shelf_refresh();
        }
        return true;
    }
    if ((key == CP_KEY_UP || key == CP_KEY_DOWN) && item_count) {
        selected = (selected + (key == CP_KEY_UP ? item_count - 1 : 1)) % item_count;
        shelf_refresh();
        return true;
    }
    if (selected_path[0] && (key == CP_KEY_ENTER || (key == CP_KEY_RIGHT && selected_folder))) {
        if (selected_sd_entry) {
            return cp_media_open_notes_sd();
        }
        if (!selected_folder) {
            if (view.notes) {
                if (!open_note(world, selected_path, mounted)) {
                    show_error("CANNOT OPEN NOTE");
                    return false;
                }
                view.shelf = false;
                cp_ui_sync_books(&view);
                return true;
            }
            if (view.music) {
                bool ok = cp_music_select(world, selected_path, true);
                const char *status = cp_music_state()->status;
                show_status(ok ? "PLAYING" : status ? status : "CANNOT PLAY TRACK");
                return ok;
            }
            return open_reader(world);
        }
        if (depth == BOOK_FOLDER_DEPTH) {
            show_error("FOLDER NESTING LIMIT");
            return false;
        }
        parent_selection[depth++] = selected;
        memcpy(folder, selected_path, strlen(selected_path) + 1);
        selected = 0;
        shelf_refresh();
        return true;
    }
    return false;
}
