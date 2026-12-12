/* Exercise the private allocator with ESP-IDF's TLSF backing a simulated
 * system heap. A contiguous host heap is not a model of board placement. */
#include "cp_qjs.h"
#include "tlsf.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static _Alignas(8) unsigned char storage[180 * 1024];
static tlsf_t system_heap;
static unsigned spans;
static unsigned span_limit = UINT32_MAX;
static unsigned attempts;
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2 };

static void *heap_caps_aligned_alloc(size_t alignment, size_t size, unsigned caps) {
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    ++attempts;
    if (spans >= span_limit)
        return NULL;
    /* Keep TLSF's host pointer table and block headers aligned. */
    void *span = tlsf_memalign(system_heap, alignment, (size + 7u) & ~(size_t)7u);
    if (span)
        ++spans;
    return span;
}

static void heap_caps_free(void *span) {
    assert(spans && tlsf_find_containing_block(tlsf_get_pool(system_heap), span) == span);
    --spans;
    tlsf_free(system_heap, span);
}

bool tlsf_check_hook(void *start, size_t size, bool is_free) {
    (void)size;
    return is_free && start != NULL;
}

static void check_empty(void) {
    assert(!spans && tlsf_check(system_heap) == 0);
    assert(tlsf_check_pool(tlsf_get_pool(system_heap)) == 0);
}

#define heap_caps_get_allocated_size tlsf_block_size
#define CP_QJS_PRIVATE_POOL 1
#include "../../components/cp_qjs/cp_qjs_pool.h"

/* Include the implementation in this standalone test to access file-private callbacks. */
#include "../../components/cp_qjs/cp_qjs.c"

static void test_segments(bool usable) {
    cp_qjs_backing_t b = {0};
    cp_qjs_result_t out = {0};
    assert(pool_open(&b.pool, &out, usable) && !spans && !out.pool_reserved_bytes);
    unsigned char *arena = backing_arena_malloc(&b, 1024);
    unsigned char *other = backing_arena_malloc(&b, 976);
    assert(arena && other && arena != other && spans == 1);
    assert(pool_header(arena)->owner == pool_header(other)->owner);
    assert(pool_header(arena)->owner->pool == &b.pool);
    backing_free(&b, arena);
    assert(spans == 1);
    assert(backing_arena_malloc(&b, 944) == arena);
    unsigned char *p = backing_calloc(&b, 1, 1021);
    assert(p && spans == 2 && !((uintptr_t)arena % 8) && !((uintptr_t)p % 8));
    assert(pool_header(arena)->owner->arena && !pool_header(p)->owner->arena);
    size_t old = pool_usable_size(p);
    for (size_t i = 0; i < old; ++i)
        assert(p[i] == 0);
    memset(p, 0x5a, usable ? old : 1021);
    size_t before = b.live_bytes;
    unsigned calls = attempts;
    /* No speculative allocation even when the payload alone would fit. */
    size_t rest = CP_POOL_LIMIT - pool_charge(&b.pool);
    assert(!backing_realloc(&b, p, rest));
    assert(attempts == calls && out.pool_budget_rejects == 1);
    span_limit = spans;
    assert(!backing_realloc(&b, p, 24000));
    assert(out.pool_heap_failures == 1 && out.pool_failures == 2);
    assert(b.live_bytes == before && p[1020] == 0x5a);
    span_limit = UINT32_MAX;
    unsigned char *grown = backing_realloc(&b, p, 24000);
    assert(grown && grown[usable ? old - 1 : 1020] == 0x5a);
    assert(b.peak_bytes == before + pool_usable_size(grown));
    assert(out.pool_segments == 3 && out.pool_span_allocations == 3 && spans == 2);
    assert(out.pool_charged_peak_bytes == out.pool_reserved_bytes + 3 * sizeof(size_t));
    assert(out.pool_charged_peak_bytes <= CP_POOL_LIMIT);
    assert(backing_realloc(&b, grown, 512) == grown);
    assert(!backing_realloc(&b, grown, 0));
    backing_free(&b, arena);
    backing_free(&b, other);
    assert(!b.live_bytes && !b.pool.direct_live && !b.pool.arena_live && !b.pool.reserved);
    assert(!backing_calloc(&b, SIZE_MAX, 2));
    pool_close(&b.pool);
    assert(!out.pool_retained_bytes);
    check_empty();
}

static void test_budget(void) {
    cp_qjs_backing_t b = {0};
    cp_qjs_result_t out = {0};
    assert(pool_open(&b.pool, &out, true));
    unsigned char *a = backing_malloc(&b, 66000);
    assert(a && pool_header(a)->requested == 66000);
    unsigned calls = attempts;
    assert(!backing_realloc(&b, a, 70000) && attempts == calls);
    assert(out.pool_budget_rejects == 1 && !out.pool_heap_failures);
    assert(backing_realloc(&b, a, 65000) == a);
    backing_free(&b, a);
    /* Simulate a defective VM teardown. Report the residue, then recover all spans. */
    assert(backing_arena_malloc(&b, 1024));
    size_t held = b.pool.reserved;
    pool_close(&b.pool);
    assert(held && held == out.pool_retained_bytes);
    check_empty();
}

static void test_claim_routing(void) {
    cp_qjs_backing_t b = {0};
    cp_qjs_result_t out = {0};
    assert(pool_open(&b.pool, &out, false) && pool_hold_guard(&b.pool));
    assert(!backing_claim(&b, NULL, 8200) && !out.pool_claim_attempts);
    void *pin = backing_calloc(&b, 1, 24008);
    assert(pin && b.pool.guard->used && out.pool_guard_hits == 1);
    size_t before = pool_charge(&b.pool);
    void *outer = backing_claim(&b, NULL, 8200);
    void *inner = backing_claim(&b, NULL, 8200);
    void *other = backing_calloc(&b, 1, 8200);
    assert(outer && inner && outer != inner && other);
    assert(pool_header(other)->owner != outer && pool_header(other)->owner != inner);
    backing_free(&b, other);
    backing_claim(&b, inner, 0);
    size_t claimed = pool_charge(&b.pool);
    unsigned char *p = backing_claim(&b, outer, 8200);
    assert(pool_header(p)->owner == outer && pool_charge(&b.pool) == claimed);
    assert(!p[0] && !p[8199] && out.pool_claim_hits == 1 && out.pool_claim_unused == 1);
    backing_free(&b, p);
    assert(pool_charge(&b.pool) == before);
    span_limit = spans;
    assert(!backing_claim(&b, NULL, 8200) && out.pool_claim_heap_misses == 1);
    span_limit = UINT32_MAX;
    assert(!backing_claim(&b, NULL, CP_POOL_LIMIT) && out.pool_claim_budget_misses == 1);
    assert(out.pool_claim_attempts == 4 && !out.pool_failures);
    backing_free(&b, pin);
    pool_close(&b.pool);
    assert(!out.pool_retained_bytes && !b.live_bytes);
    check_empty();
}

#if UINTPTR_MAX == UINT32_MAX
/* Force a real QuickJS exception after reservation, before payload handoff. */
static JSRuntime *limit_rt;
static void *limit_claim(void *opaque, void *token, size_t bytes) {
    void *p = backing_claim(opaque, token, bytes);
    if (!token && p) {
        JSMemoryUsage usage;
        JS_ComputeMemoryUsage(limit_rt, &usage);
        JS_SetMemoryLimit(limit_rt, usage.malloc_size + 4096);
    }
    return p;
}

static void test_builtin(void) {
    cp_world_t world;
    cp_init(&world);
    cp_qjs_result_t out;
    cp_qjs_opts_t opts = {.segmented_pool = true,
                          .arena_kib = 1,
                          .guard_large_slot = true,
                          .mem_limit_bytes = 112 * 1024};
    const char *src = "let a=new Uint8Array(24000);a[23999]=77;"
                      "let b=new Uint8Array(8192);b[0]=12;a[23999]+b[0]+b[8191]";
    for (unsigned arm = 0; arm < 2; ++arm) {
        opts.preclaim_8k = arm != 0;
        void *load = tlsf_malloc(system_heap, 32768);
        assert(load);
        assert(cp_qjs_eval(&world, CP_QJS_PROBE, src, &opts, &out));
        assert(!strcmp(out.value, "89") && out.pool_guard_hits == 1);
        assert(out.pool_claim_attempts == arm && out.pool_claim_hits == arm);
        assert(!out.pool_claim_unused && !out.pool_retained_bytes && !out.backing_retained_bytes);
        assert(out.pool_charged_peak_bytes <= CP_POOL_LIMIT);
        printf("  builtin +32 KiB pressure claim=%u charged=%zu B\n", arm,
               out.pool_charged_peak_bytes);
        tlsf_free(system_heap, load);
        check_empty();
    }
    /* User getters run on the ordinary array-like conversion path. The nested
     * allocation is eligible, then the outer constructor is interrupted. */
    assert(cp_qjs_eval(&world, CP_QJS_PROBE,
                       "let a=new Uint8Array(24000);let n=0;"
                       "try{new Uint8Array(-1)}catch(e){n++}"
                       "try{new Uint8Array({get length(){throw new Uint8Array(8192).length}})}"
                       "catch(e){n+=e}n+a[23999]",
                       &opts, &out));
    assert(!strcmp(out.value, "8193") && out.pool_guard_hits == 1 && out.pool_claim_attempts == 1 &&
           out.pool_claim_hits == 1 && !out.pool_retained_bytes && !out.backing_retained_bytes);
    check_empty();
    cp_qjs_vm_t vm = {0};
    assert(start_vm(&vm, &world, CP_QJS_PROBE, &opts, &out));
    limit_rt = vm.rt;
    cp_qjs_set_claim_hook(vm.rt, limit_claim);
    JSValue value = JS_Eval(vm.ctx, src, strlen(src), "claim.js", JS_EVAL_TYPE_GLOBAL);
    assert(JS_IsException(value) && out.pool_claim_unused == 1 && !out.pool_claim_hits);
    JS_FreeValue(vm.ctx, JS_GetException(vm.ctx));
    finish_vm(&vm, false);
    assert(!out.pool_retained_bytes && !out.backing_retained_bytes);
    check_empty();
}
#endif

static void test_vm(void) {
    cp_world_t world;
    cp_init(&world);
    cp_qjs_result_t result;
    cp_qjs_opts_t opts = {.segmented_pool = true,
                          .esp_usable_size = true,
                          .arena_kib = 4,
                          .mem_limit_bytes = 256 * 1024};
    span_limit = 1;
    assert(!cp_qjs_watch_start(&world, "1", &opts, &result));
    assert(!spans && world.qjs == CP_QJS_NONE && result.pool_segments == 1 &&
           result.pool_heap_failures && result.backing_peak_bytes && !result.pool_retained_bytes);
    check_empty();
    span_limit = UINT32_MAX;
    assert(!cp_qjs_watch_start(&world, "1", &opts, &result));
    assert(!spans && world.qjs == CP_QJS_NONE && result.pool_budget_rejects &&
           result.backing_peak_bytes && !result.backing_retained_bytes);
    check_empty();
#if UINTPTR_MAX == UINT32_MAX
    opts.arena_kib = 1;
    opts.mem_limit_bytes = 112 * 1024;
    for (int mode = 0; mode < 2; ++mode) {
        opts.esp_usable_size = mode != 0;
        void *pressure = tlsf_malloc(system_heap, 32768);
        assert(pressure);
        assert(cp_qjs_eval(
            &world, CP_QJS_PROBE,
            "(async()=>{let a=new Uint8Array(24000);await sleep(16);return a.length})()", &opts,
            &result));
        assert(!strcmp(result.value, "24000") && !result.pool_failures && !spans &&
               result.pool_arena_peak_bytes && result.pool_direct_peak_bytes &&
               result.pool_largest_span_bytes >= 24000 &&
               result.pool_charged_peak_bytes <= CP_POOL_LIMIT && !result.pool_retained_bytes &&
               !result.backing_retained_bytes);
        printf("  +32 KiB pressure u=%d VM=%zu B outer=%zu B charged=%zu B\n", mode,
               result.backing_peak_bytes, result.pool_reserved_bytes,
               result.pool_charged_peak_bytes);
        tlsf_free(system_heap, pressure);
        check_empty();
        cp_qjs_watch_t *watch = cp_qjs_watch_start(
            &world,
            "(async()=>{let a=[new Uint8Array(8192),new Uint8Array(8192),new Uint8Array(8192)];"
            "await sleep(100);return a[2].length})()",
            &opts, &result);
        assert(watch && spans && result.pool_charged_peak_bytes <= CP_POOL_LIMIT);
        cp_qjs_watch_stop(&watch);
        assert(!watch && !result.pool_failures && world.qjs == CP_QJS_NONE &&
               !result.pool_retained_bytes && !result.backing_retained_bytes);
        check_empty();
    }
#endif
}

int main(void) {
    /* An even bitmap word count keeps TLSF's pointer table aligned on 64-bit hosts. */
    system_heap = tlsf_create_with_pool(storage, sizeof(storage), 256u * 1024u);
    assert(system_heap);
    test_segments(false);
    test_segments(true);
    test_budget();
    test_claim_routing();
#if UINTPTR_MAX == UINT32_MAX
    test_builtin();
#endif
    test_vm();
    puts("[PASS] demand pool admission, routing, realloc and teardown");
    return 0;
}
