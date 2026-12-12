#include "skk_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DICTIONARY_PARTITION_SIZE = 0x180000 };

typedef struct {
    uint64_t key;
    uint32_t offset;
    const char *reading;
    size_t length;
} entry_t;

static int compare_entries(const void *left, const void *right) {
    const entry_t *a = left;
    const entry_t *b = right;
    int order = skk_entry_cmp(a->key, a->reading, a->length, b->key, b->reading, b->length);
    if (order || a->offset == b->offset) {
        return order;
    }
    return a->offset < b->offset ? -1 : 1;
}

static bool write_index(skk_blob_t block, size_t count, uint32_t text_offset, uint64_t *keys,
                        uint32_t *offsets) {
    if (count == 0) {
        return true;
    }
    entry_t *entries = malloc(count * sizeof(*entries));
    if (!entries) {
        return false;
    }
    size_t entries_read = 0;
    bool ok = skk_index_build(block, keys, offsets, count, &entries_read) == SKK_OK;
    if (ok && entries_read == count) {
        for (size_t i = 0; i < count; i++) {
            const char *reading = (const char *)block.base + offsets[i];
            entries[i] = (entry_t){keys[i], offsets[i] + text_offset, reading,
                                   (size_t)(strchr(reading, ' ') - reading)};
        }
        qsort(entries, count, sizeof(*entries), compare_entries);
        for (size_t i = 0; i < count; i++) {
            keys[i] = entries[i].key;
            offsets[i] = entries[i].offset;
        }
    } else {
        ok = false;
    }
    free(entries);
    return ok;
}

static bool valid_utf8(skk_blob_t text) {
    for (size_t i = 0; i < text.len;) {
        size_t length = 0;
        uint32_t cp = skk_utf8_decode((const char *)text.base, text.len, i, &length);
        if (cp == 0 || (cp == 0xfffd && length == 1) || length == 0) {
            return false;
        }
        i += length;
    }
    return true;
}

static const char *prepare(const char *source_path, const char *image_path, uint8_t *image) {
    static uint8_t source[DICTIONARY_PARTITION_SIZE + 1];
    FILE *file = fopen(source_path, "rb");
    if (!file) {
        return "Cannot open input dictionary";
    }
    size_t length = fread(source, 1, sizeof(source), file);
    bool read_error = ferror(file);
    fclose(file);
    if (read_error || length > DICTIONARY_PARTITION_SIZE) {
        return "Cannot read input dictionary or it exceeds the partition size";
    }
    skk_blob_t text = {source, length};
    skk_blob_t ari, nasi;
    if (!valid_utf8(text) || skk_text_split(text, &ari, &nasi) != SKK_OK) {
        return "Expected UTF-8 SKK-JISYO with okuri-ari and okuri-nasi sections";
    }
    size_t n_ari = 0;
    size_t n_nasi = 0;
    skk_index_build(ari, NULL, NULL, 0, &n_ari);
    skk_index_build(nasi, NULL, NULL, 0, &n_nasi);
    if (n_ari + n_nasi == 0) {
        return "The dictionary has no entries";
    }
    skk_image_hdr_t header = {
        .magic = SKK_IMAGE_MAGIC,
        .version = SKK_IMAGE_VERSION,
        .alphabet_crc32 = skk_alphabet_crc32(),
        .nasi_count = (uint32_t)n_nasi,
        .ari_count = (uint32_t)n_ari,
        .nasi_keys_off = sizeof(header),
        .ari_keys_off = sizeof(header) + (uint32_t)(n_nasi * sizeof(uint64_t)),
    };
    header.nasi_offs_off = header.ari_keys_off + (uint32_t)(n_ari * sizeof(uint64_t));
    header.ari_offs_off = header.nasi_offs_off + (uint32_t)(n_nasi * sizeof(uint32_t));
    header.text_off = header.ari_offs_off + (uint32_t)(n_ari * sizeof(uint32_t));
    header.text_len = (uint32_t)length;
    header.image_len = header.text_off + header.text_len;
    if (header.image_len > DICTIONARY_PARTITION_SIZE) {
        return "Dictionary and indexes exceed the 1.5 MiB SKK partition";
    }
    if (!write_index(nasi, n_nasi, header.text_off + (uint32_t)(nasi.base - text.base),
                     (uint64_t *)(image + header.nasi_keys_off),
                     (uint32_t *)(image + header.nasi_offs_off)) ||
        !write_index(ari, n_ari, header.text_off + (uint32_t)(ari.base - text.base),
                     (uint64_t *)(image + header.ari_keys_off),
                     (uint32_t *)(image + header.ari_offs_off))) {
        return "Cannot build dictionary indexes";
    }
    memcpy(image + header.text_off, source, length);
    header.payload_crc32 = skk_crc32(0, image + sizeof(header), header.image_len - sizeof(header));
    memcpy(image, &header, sizeof(header));
    skk_dict_t dict;
    if (skk_dict_open(&dict, (skk_blob_t){image, header.image_len}, SKK_OPEN_VERIFY) != SKK_OK ||
        skk_index_verify(&dict, SKK_BLK_ARI, NULL) != SKK_OK ||
        skk_index_verify(&dict, SKK_BLK_NASI, NULL) != SKK_OK) {
        return "Dictionary image failed verification";
    }
    file = fopen(image_path, "wbx");
    if (!file) {
        return "Cannot create output image (the output path must be new)";
    }
    bool wrote = fwrite(image, 1, header.image_len, file) == header.image_len;
    if (fclose(file) != 0 || !wrote) {
        remove(image_path);
        return "Cannot write output image";
    }
    printf("%u bytes, %u okuri-ari and %u okuri-nasi entries\n", header.image_len, header.ari_count,
           header.nasi_count);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: skk-prepare <UTF-8 SKK-JISYO> <new output image>\n");
        return EXIT_FAILURE;
    }
    const uint16_t endian = 1;
    if (*(const uint8_t *)&endian != 1) {
        fprintf(stderr, "A little-endian host is required\n");
        return EXIT_FAILURE;
    }
    uint8_t *image = malloc(DICTIONARY_PARTITION_SIZE);
    const char *error = image ? prepare(argv[1], argv[2], image) : "Cannot allocate image buffer";
    free(image);
    if (error) {
        fprintf(stderr, "%s\n", error);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
