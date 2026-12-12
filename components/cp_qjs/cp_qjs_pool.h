#pragma once

#include <stdlib.h>

#ifndef CP_QJS_CLAIM_TRACE
#define CP_QJS_CLAIM_TRACE(event, bytes) ((void)0)
#endif

/* Diagnostic, private to cp_qjs.c. Only the owning VM accesses this list.
 * QuickJS already packs objects into arenas. Avoid another TLSF index in
 * every segment by pairing common arena refills and sizing other spans to fit. */
enum { CP_POOL_LIMIT = 128u * 1024u, CP_POOL_PAGE = 1024u };

typedef struct cp_pool_segment cp_pool_segment_t;
typedef struct {
    cp_pool_segment_t *head;
    cp_pool_segment_t *guard;
    cp_qjs_result_t *result;
    size_t reserved;
    size_t arena_live;
    size_t direct_live;
    unsigned count;
    bool report_usable;
} cp_pool_t;

struct cp_pool_segment {
    cp_pool_segment_t *next;
    cp_pool_t *pool;
    size_t bytes;
    uint8_t used;
    bool paired;
    bool arena;
    _Alignas(8) unsigned char data[];
};

/* js_malloc_usable_size has no opaque argument. Every block identifies its
 * owning span, even while the caller is moving a block between spans. */
typedef struct {
    cp_pool_segment_t *owner;
    uint32_t requested;
    _Alignas(8) unsigned char data[];
} cp_pool_block_t;

static bool pool_open(cp_pool_t *pool, cp_qjs_result_t *out, bool report_usable) {
    out->pool_requested_bytes = CP_POOL_LIMIT;
#if defined(ESP_PLATFORM) &&                                                                       \
    (!defined(CONFIG_HEAP_POISONING_DISABLED) || defined(CONFIG_HEAP_TASK_TRACKING))
    /* Those modes can add metadata outside the measured usable payload. */
    ++out->pool_failures;
    return false;
#endif
    pool->result = out;
    pool->report_usable = report_usable;
    return true;
}

static cp_pool_block_t *pool_header(const void *ptr) {
    return (cp_pool_block_t *)((unsigned char *)ptr - offsetof(cp_pool_block_t, data));
}

static size_t pool_usable_size(const void *ptr) {
    if (!ptr)
        return 0;
    cp_pool_segment_t *s = pool_header(ptr)->owner;
    return s->paired ? CP_POOL_PAGE : s->bytes - sizeof(*s) - sizeof(cp_pool_block_t);
}

static size_t pool_charge(const cp_pool_t *pool) {
    return pool->reserved + pool->count * sizeof(size_t);
}

static cp_pool_segment_t *pool_reserve(cp_pool_t *pool, size_t bytes, bool *budget) {
    /* ESP-IDF 6.1 non-poisoned TLSF: the outer charge is the usable block
     * plus one size_t. Allow alignment rounding and an unsplittable trailing
     * fragment (< four words) BEFORE asking for the span. Leading alignment
     * gaps are free blocks. Never speculate on space recovered by realloc. */
    const size_t overhead = 8u + 5u * sizeof(size_t);
    size_t remaining = CP_POOL_LIMIT - pool_charge(pool);
    *budget = remaining < overhead || bytes > remaining - overhead;
    if (*budget)
        return NULL;
    cp_pool_segment_t *s = heap_caps_aligned_alloc(8, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s)
        return NULL;
    size_t actual = heap_caps_get_allocated_size(s);
    if (actual < bytes || actual > remaining - sizeof(size_t)) {
        /* Reject unknown allocator layouts instead of publishing the span. */
        heap_caps_free(s);
        *budget = true;
        return NULL;
    }
    s->bytes = actual;
    s->pool = pool;
    s->next = pool->head;
    s->used = 0;
    pool->head = s;
    pool->reserved += actual;
    ++pool->count;
    cp_qjs_result_t *out = pool->result;
    ++out->pool_span_allocations;
    if (pool->count > out->pool_segments)
        out->pool_segments = pool->count;
    if (actual > out->pool_largest_span_bytes)
        out->pool_largest_span_bytes = actual;
    if (pool->reserved > out->pool_reserved_bytes)
        out->pool_reserved_bytes = pool->reserved;
    if (pool_charge(pool) > out->pool_charged_peak_bytes)
        out->pool_charged_peak_bytes = pool_charge(pool);
    return s;
}

static void pool_unlink_span(cp_pool_t *pool, cp_pool_segment_t *s) {
    cp_pool_segment_t **link = &pool->head;
    while (*link != s)
        link = &(*link)->next;
    *link = s->next;
    pool->reserved -= s->bytes;
    --pool->count;
    heap_caps_free(s);
}

static bool pool_hold_guard(cp_pool_t *pool) {
    bool budget;
    cp_pool_segment_t *s = pool_reserve(pool, 24u * 1024u, &budget);
    if (!s) {
        ++pool->result->pool_failures;
        if (budget)
            ++pool->result->pool_budget_rejects;
        else
            ++pool->result->pool_heap_failures;
        return false;
    }
    s->paired = false;
    s->arena = false;
    pool->guard = s;
    return true;
}

/* A claim is linked and charged, but not visible to any other allocation.
 * Only its constructor holds the token. A miss leaves the normal bounded
 * allocation path intact and does not count as a terminal pool failure. */
static cp_pool_segment_t *pool_claim(cp_pool_t *pool, size_t size) {
    if (!pool->guard || !pool->guard->used || !size || size > CP_POOL_LIMIT)
        return NULL;
    size_t bytes = sizeof(cp_pool_segment_t) + sizeof(cp_pool_block_t) + size;
    ++pool->result->pool_claim_attempts;
    CP_QJS_CLAIM_TRACE('B', bytes);
    bool budget;
    cp_pool_segment_t *s = pool_reserve(pool, bytes, &budget);
    if (!s) {
        if (budget)
            ++pool->result->pool_claim_budget_misses;
        else
            ++pool->result->pool_claim_heap_misses;
        CP_QJS_CLAIM_TRACE(budget ? 'Q' : 'N', bytes);
        return NULL;
    }
    s->paired = false;
    s->arena = false;
    return s;
}

static void *pool_allocate_span(cp_pool_t *pool, size_t size, bool arena, cp_pool_segment_t *s) {
    cp_qjs_result_t *out = pool->result;
    bool budget = true;
    if (!size || size > CP_POOL_LIMIT)
        goto fail;
    /* Only arena_new can request these slots. A same-size ArrayBuffer
     * always receives its own independently releasable segment. */
    bool paired = arena && size > 896u && size <= CP_POOL_PAGE;
    cp_pool_segment_t *guard = pool->guard;
    if (s) {
        if (arena || s->pool != pool || s->used || s->paired || s == guard ||
            size > s->bytes - sizeof(*s) - sizeof(cp_pool_block_t))
            abort();
        ++out->pool_claim_hits;
        CP_QJS_CLAIM_TRACE('H', s->bytes);
    } else if (!arena && size >= 16384 && guard && !guard->used &&
               size <= guard->bytes - sizeof(*guard) - sizeof(cp_pool_block_t)) {
        s = guard;
        ++out->pool_guard_hits;
        CP_QJS_CLAIM_TRACE('G', size);
    }
    const size_t stride = sizeof(cp_pool_block_t) + CP_POOL_PAGE;
    if (paired) {
        for (s = pool->head; s; s = s->next)
            if (s->paired && s->used != 3u)
                break;
        if (!s)
            s = pool_reserve(pool, sizeof(*s) + 2u * stride, &budget);
    }
    if (!s) {
        /* A single slot can still fit when a pair would cross the cap. */
        paired = false;
        s = pool_reserve(pool, sizeof(*s) + sizeof(cp_pool_block_t) + size, &budget);
        if (!s)
            goto fail;
    }
    s->arena = arena;
    s->paired = paired;
    unsigned slot = s->used & 1u;
    s->used |= (uint8_t)(1u << slot);
    cp_pool_block_t *block = (cp_pool_block_t *)(s->data + slot * stride);
    block->owner = s;
    block->requested = (uint32_t)size;
    size_t usable = pool_usable_size(block->data);
    if (usable > size)
        memset(block->data + size, 0, usable - size);
    size_t *live = arena ? &pool->arena_live : &pool->direct_live;
    size_t *peak = arena ? &out->pool_arena_peak_bytes : &out->pool_direct_peak_bytes;
    *live += usable;
    if (*live > *peak)
        *peak = *live;
    return block->data;
fail:
    ++out->pool_failures;
    if (budget)
        ++out->pool_budget_rejects;
    else
        ++out->pool_heap_failures;
    return NULL;
}

static void *pool_allocate(cp_pool_t *pool, size_t size, bool arena) {
    return pool_allocate_span(pool, size, arena, NULL);
}

static void pool_release(cp_pool_t *pool, void *ptr) {
    cp_pool_block_t *block = pool_header(ptr);
    cp_pool_segment_t *s = block->owner;
    if (s->pool != pool)
        abort(); /* Never route a foreign pointer to the system allocator. */
    size_t *live = s->arena ? &pool->arena_live : &pool->direct_live;
    *live -= pool_usable_size(ptr);
    unsigned slot = (unsigned char *)block != s->data;
    s->used &= (uint8_t)~(1u << slot);
    if (!s->used && s != pool->guard)
        pool_unlink_span(pool, s);
}

static void pool_close(cp_pool_t *pool) {
    if (!pool->result)
        return;
    if (pool->guard && !pool->guard->used)
        pool_unlink_span(pool, pool->guard);
    pool->result->pool_retained_bytes = pool->reserved;
    while (pool->head) {
        cp_pool_segment_t *s = pool->head;
        pool->head = s->next;
        heap_caps_free(s);
    }
    *pool = (cp_pool_t){0};
}
