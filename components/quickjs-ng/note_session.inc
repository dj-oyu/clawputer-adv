/* Read live lexical and ordinary bindings without invoking getters. */
void cp_js_visit_bindings(JSContext *ctx, void (*visit)(void *, const char *, bool, bool),
                          void *opaque) {
    JSObject *objects[] = {JS_VALUE_GET_OBJ(ctx->global_var_obj), JS_VALUE_GET_OBJ(ctx->global_obj)};
    for (int k = 0; k < 2; k++) {
        JSObject *obj = objects[k];
        JSShapeProperty *prop = get_shape_prop(obj->shape);
        for (unsigned i = 0; i < obj->shape->prop_count; i++, prop++) {
            if (!prop->atom || !(prop->flags & JS_PROP_ENUMERABLE) ||
                (prop->flags & JS_PROP_TMASK) != JS_PROP_NORMAL ||
                JS_AtomGetKind(ctx, prop->atom) != JS_ATOM_KIND_STRING ||
                (k && find_own_property1(objects[0], prop->atom)))
                continue;
            JSValue value = obj->prop[i].u.value;
            if (JS_IsUninitialized(value))
                continue;
            const char *name = JS_AtomToCString(ctx, prop->atom);
            if (!name) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                return;
            }
            const uint8_t *p = (const uint8_t *)name;
            bool valid = *p && lre_js_is_ident_first(utf8_decode(p, &p));
            while (valid && *p)
                valid = lre_js_is_ident_next(utf8_decode(p, &p));
            if (valid)
                visit(opaque, name, JS_IsFunction(ctx, value), k == 0);
            JS_FreeCString(ctx, name);
        }
    }
}

/* A failed cell must not leave work queued for a later run. */
void cp_js_clear_jobs(JSRuntime *rt) {
    struct list_head *el, *next;
    list_for_each_safe(el, next, &rt->job_list) {
        JSJobEntry *job = list_entry(el, JSJobEntry, link);
        list_del(el);
        for (int i = 0; i < job->argc; i++)
            JS_FreeValueRT(rt, job->argv[i]);
        js_free_rt(rt, job);
    }
}
