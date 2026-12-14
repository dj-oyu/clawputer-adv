"""Generate the firmware or diagnostic QuickJS source without editing upstream."""

import sys
from pathlib import Path


def firmware(source: str) -> str:
    default = "#define JS_ARENA_SIZE              4096"
    if source.count(default) != 1:
        raise ValueError("Review the firmware arena size against the new QuickJS source")
    return source.replace(default, "#define JS_ARENA_SIZE              1024")


def overlay(source: str) -> str:
    def replace(old: str, new: str) -> None:
        nonlocal source
        if source.count(old) != 1:
            raise ValueError(f"QuickJS arena experiment needs review: expected exactly one {old!r}")
        source = source.replace(old, new)

    replace("    JSArenaState arena_state;", """    JSArenaState arena_state;
    unsigned cp_arena_bytes;
    void *(*cp_arena_malloc)(void *, size_t);
    void *(*cp_claim)(void *, void *, size_t);""")
    replace("ar = rt->mf.js_malloc(rt->malloc_state.opaque,",
            "ar = rt->cp_arena_malloc(rt->malloc_state.opaque,")
    replace("n_blocks = (JS_ARENA_SIZE - sizeof(JSArena)) / block_size;",
            "n_blocks = (rt->cp_arena_bytes - sizeof(JSArena)) / block_size;")
    signature = "JSRuntime *JS_NewRuntime2(const JSMallocFunctions *mf, void *opaque)"
    custom = ("JSRuntime *cp_qjs_new_runtime(const JSMallocFunctions *mf, void *opaque, unsigned kib, "
              "void *(*arena_malloc)(void *, size_t))")
    replace(signature + "\n{", f"""{custom};

{signature}
{{
    return cp_qjs_new_runtime(mf, opaque, 0, mf->js_malloc);
}}

{custom}
{{""")
    replace("    rt->malloc_state = ms;\n    js_arena_init(rt);", """    rt->malloc_state = ms;
    rt->cp_arena_bytes = kib ? kib * 1024u : JS_ARENA_SIZE;
    rt->cp_arena_malloc = arena_malloc;
    js_arena_init(rt);""")
    replace("    rt = mf->js_calloc(opaque, 1, sizeof(JSRuntime));", """    if (kib != 0 && kib != 1 && kib != 2 && kib != 4)
        return NULL;
    rt = mf->js_calloc(opaque, 1, sizeof(JSRuntime));""")
    # Only the stack frame constructing this buffer owns its reservation.
    # Thread it to the exact large calloc, after the original logical guard.
    # A nested allocation or GC cannot accidentally consume the token.
    replace("static no_inline void *arena_calloc_large(JSRuntime *rt, size_t size)",
            """void cp_qjs_set_claim_hook(JSRuntime *rt, void *(*hook)(void *, void *, size_t));
void cp_qjs_set_claim_hook(JSRuntime *rt, void *(*hook)(void *, void *, size_t))
{
    rt->cp_claim = hook;
}

static no_inline void *arena_calloc_large(JSRuntime *rt, size_t size, void **claim)""")
    replace("""    b = rt->mf.js_calloc(rt->malloc_state.opaque, 1,
                         sizeof(JSMallocBlockHeader) + size);""",
            """    if (claim) {
        b = rt->cp_claim(rt->malloc_state.opaque, *claim,
                         sizeof(JSMallocBlockHeader) + size);
        *claim = NULL;
    } else {
        b = rt->mf.js_calloc(rt->malloc_state.opaque, 1,
                             sizeof(JSMallocBlockHeader) + size);
    }""")
    replace("return arena_calloc_large(rt, n);", "return arena_calloc_large(rt, n, NULL);")
    replace("void *js_calloc_rt(JSRuntime *rt, size_t count, size_t size)\n{",
            "static void *cp_calloc_rt(JSRuntime *rt, size_t count, size_t size, void **claim)\n{")
    replace("    ptr = js_arena_calloc(rt, count, size);",
            """    ptr = claim ? arena_calloc_large(rt, size, claim)
                : js_arena_calloc(rt, count, size);""")
    replace("void *js_malloc_rt(JSRuntime *rt, size_t size)\n{",
            """void *js_calloc_rt(JSRuntime *rt, size_t count, size_t size)
{
    return cp_calloc_rt(rt, count, size, NULL);
}

void *js_malloc_rt(JSRuntime *rt, size_t size)
{""")
    replace("""    obj = js_create_from_ctor(ctx, new_target, class_id);
    if (JS_IsException(obj))
        return obj;
    /* XXX: we are currently limited to 2 GB */""",
            """    // Only internal fixed-size ordinary buffers. The typed array
    // length has passed ToIndex. No external buffer or prototype getter.
    void *claim = NULL;
    if (rt->cp_claim && alloc_flag && !buf && !max_len && len == 8192 &&
        class_id == JS_CLASS_ARRAY_BUFFER && JS_IsUndefined(new_target) &&
        rt->malloc_state.malloc_size + 8192 <= rt->malloc_state.malloc_limit - 1)
        claim = rt->cp_claim(rt->malloc_state.opaque, NULL,
                             sizeof(JSMallocBlockHeader) + 8192);
    obj = js_create_from_ctor(ctx, new_target, class_id);
    if (JS_IsException(obj)) {
        if (claim)
            rt->cp_claim(rt->malloc_state.opaque, claim, 0);
        return obj;
    }
    /* XXX: we are currently limited to 2 GB */""")
    replace("            abuf->data = js_mallocz(ctx, max_int(len, 1));",
            """            if (claim) {
                abuf->data = cp_calloc_rt(rt, 1, len, &claim);
                if (!abuf->data) {
                    if (claim) {
                        rt->cp_claim(rt->malloc_state.opaque, claim, 0);
                        claim = NULL;
                    }
                    JS_ThrowOutOfMemory(ctx);
                }
            } else {
                abuf->data = js_mallocz(ctx, max_int(len, 1));
            }""")
    replace(""" fail:
    JS_FreeValue(ctx, obj);
    js_free(ctx, abuf);""", """ fail:
    if (claim)
        rt->cp_claim(rt->malloc_state.opaque, claim, 0);
    JS_FreeValue(ctx, obj);
    js_free(ctx, abuf);""")
    return source


if __name__ == "__main__":
    upstream = Path(__file__).parent / "upstream" / "quickjs.c"
    output = Path(sys.argv[1])
    if output.resolve() == upstream.resolve():
        raise ValueError("Output must be separate from upstream")
    source = upstream.read_text(encoding="utf-8")
    transform = firmware if sys.argv[2:] == ["--firmware"] else overlay
    if sys.argv[2:] != ["--host"]:
        source = transform(source)
    helpers = upstream.parent.parent / "note_session.inc"
    output.write_text(source + "\n" + helpers.read_text(encoding="utf-8"), encoding="utf-8")
