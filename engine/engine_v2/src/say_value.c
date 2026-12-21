#include "say_value.h"
#include "say_chunk.h"
#include "say_vm.h"
#include <math.h>

#define GC_INITIAL_THRESHOLD (1024u * 64u)
#define GC_GROW_FACTOR       2u
#define MAP_MAX_LOAD         0.70

static void *gc_alloc_obj(SayVM *vm, size_t size, ObjType type) {
    SayGC *gc = &vm->gc;
#ifdef SAY_GC_STRESS
    if (gc->gc_enabled) {
        say_gc_collect(vm);
    }
#else
    if (gc->gc_enabled && gc->bytes_allocated > gc->next_gc) {
        say_gc_collect(vm);
    }
#endif
    Obj *obj = (Obj *)say_xmalloc(size);
    memset(obj, 0, size);
    obj->type = type;
    obj->marked = false;
    obj->next = gc->objects;
    gc->objects = obj;
    gc->bytes_allocated += size;
    return obj;
}

static size_t obj_size_estimate(const Obj *obj) {
    switch (obj->type) {
        case OBJ_STRING: {
            const ObjString *s = (const ObjString *)obj;
            return sizeof(ObjString) + s->len + 1;
        }
        case OBJ_LIST:      return sizeof(ObjList);
        case OBJ_MAP:       return sizeof(ObjMap);
        case OBJ_FUNC:      return sizeof(ObjFunc);
        case OBJ_BLUEPRINT: return sizeof(ObjBlueprint);
        case OBJ_INSTANCE:  return sizeof(ObjInstance);
    }
    return sizeof(Obj);
}

static void free_obj(SayGC *gc, Obj *obj) {
    size_t sz = obj_size_estimate(obj);
    switch (obj->type) {
        case OBJ_STRING:
            break;
        case OBJ_LIST: {
            ObjList *l = (ObjList *)obj;
            if (l->cap > 0) gc->bytes_allocated -= l->cap * sizeof(Value);
            free(l->items);
            break;
        }
        case OBJ_MAP: {
            ObjMap *m = (ObjMap *)obj;
            if (m->cap > 0) gc->bytes_allocated -= m->cap * sizeof(MapEntry);
            free(m->entries);
            free(m->order);
            break;
        }
        case OBJ_FUNC: {
            ObjFunc *f = (ObjFunc *)obj;
            say_chunk_free(&f->chunk);
            free(f->param_names);
            free(f->defaults);
            break;
        }
        case OBJ_BLUEPRINT: {
            ObjBlueprint *b = (ObjBlueprint *)obj;
            free(b->param_names);
            break;
        }
        case OBJ_INSTANCE:
            break;
    }
    if (gc->bytes_allocated >= sz) gc->bytes_allocated -= sz;
    else gc->bytes_allocated = 0;
    free(obj);
}

void say_gc_init(SayGC *gc) {
    memset(gc, 0, sizeof(*gc));
    gc->next_gc = GC_INITIAL_THRESHOLD;
    gc->gc_enabled = true;
}

void say_gc_free_all(SayGC *gc) {
    Obj *o = gc->objects;
    while (o) {
        Obj *next = o->next;
        free_obj(gc, o);
        o = next;
    }
    gc->objects = NULL;
    gc->strings = NULL;
    free(gc->gray_stack);
    gc->gray_stack = NULL;
    gc->gray_count = 0;
    gc->gray_cap = 0;
    free(gc->temp_roots);
    gc->temp_roots = NULL;
    gc->temp_count = 0;
    gc->temp_cap = 0;
    gc->bytes_allocated = 0;
}

void say_gc_push_temp(SayGC *gc, Value v) {
    if (gc->temp_count == gc->temp_cap) {
        size_t nc = gc->temp_cap ? gc->temp_cap * 2 : 16;
        gc->temp_roots = (Value *)say_xrealloc(gc->temp_roots, nc * sizeof(Value));
        gc->temp_cap = nc;
    }
    gc->temp_roots[gc->temp_count++] = v;
}

void say_gc_pop_temp(SayGC *gc, size_t n) {
    if (n <= gc->temp_count) gc->temp_count -= n;
    else gc->temp_count = 0;
}

void say_gc_mark_obj(SayGC *gc, Obj *obj) {
    if (!obj || obj->marked) return;
    obj->marked = true;
    if (gc->gray_count == gc->gray_cap) {
        size_t nc = gc->gray_cap ? gc->gray_cap * 2 : 64;
        gc->gray_stack = (Obj **)say_xrealloc(gc->gray_stack, nc * sizeof(Obj *));
        gc->gray_cap = nc;
    }
    gc->gray_stack[gc->gray_count++] = obj;
}

void say_gc_mark_value(SayGC *gc, Value v) {
    if (v.type == VAL_OBJ) say_gc_mark_obj(gc, v.as.obj);
}

/* Iterative gray-stack trace — guaranteed O(1) C stack depth */
static void trace_blacken_all(SayGC *gc) {
    while (gc->gray_count > 0) {
        Obj *obj = gc->gray_stack[--gc->gray_count];
        switch (obj->type) {
            case OBJ_STRING:
                break;
            case OBJ_LIST: {
                ObjList *l = (ObjList *)obj;
                for (size_t i = 0; i < l->count; i++) {
                    say_gc_mark_value(gc, l->items[i]);
                }
                break;
            }
            case OBJ_MAP: {
                ObjMap *m = (ObjMap *)obj;
                for (size_t i = 0; i < m->cap; i++) {
                    if (m->entries[i].occupied) {
                        say_gc_mark_obj(gc, (Obj *)m->entries[i].key);
                        say_gc_mark_value(gc, m->entries[i].val);
                    }
                }
                break;
            }
            case OBJ_FUNC: {
                ObjFunc *f = (ObjFunc *)obj;
                say_gc_mark_obj(gc, (Obj *)f->name);
                for (size_t i = 0; i < f->chunk.const_count; i++) {
                    say_gc_mark_value(gc, f->chunk.consts[i]);
                }
                for (int i = 0; i < f->arity; i++) {
                    say_gc_mark_obj(gc, (Obj *)f->param_names[i]);
                    if (f->defaults) say_gc_mark_value(gc, f->defaults[i]);
                }
                break;
            }
            case OBJ_BLUEPRINT: {
                ObjBlueprint *b = (ObjBlueprint *)obj;
                say_gc_mark_obj(gc, (Obj *)b->name);
                say_gc_mark_obj(gc, (Obj *)b->parent);
                say_gc_mark_obj(gc, (Obj *)b->parent_name);
                for (int i = 0; i < b->param_count; i++) {
                    say_gc_mark_obj(gc, (Obj *)b->param_names[i]);
                }
                say_gc_mark_obj(gc, (Obj *)b->methods);
                break;
            }
            case OBJ_INSTANCE: {
                ObjInstance *inst = (ObjInstance *)obj;
                say_gc_mark_obj(gc, (Obj *)inst->bp);
                say_gc_mark_obj(gc, (Obj *)inst->fields);
                break;
            }
        }
    }
}

static void intern_remove_white(ObjMap *strings) {
    if (!strings) return;
    for (size_t i = 0; i < strings->cap; i++) {
        MapEntry *e = &strings->entries[i];
        if (e->occupied && !e->key->obj.marked) {
            e->occupied = false;
            e->tombstone = true;
            e->key = NULL;
            e->val = val_nothing();
            strings->count--;
        }
    }
    strings->order_count = 0; /* intern table does not need insertion order */
}

void say_gc_collect(SayVM *vm) {
    SayGC *gc = &vm->gc;
    bool prev_enabled = gc->gc_enabled;
    gc->gc_enabled = false;

    /* 1. Mark all VM roots (stack, frames, globals, try handlers, temp_roots) */
    say_vm_mark_roots(vm);
    for (size_t i = 0; i < gc->temp_count; i++) {
        say_gc_mark_value(gc, gc->temp_roots[i]);
    }

    /* 2. Iteratively trace reachable graph via gray stack */
    trace_blacken_all(gc);

    /* 3. Remove unmarked strings from weak intern table, keeping the table shell alive */
    intern_remove_white(gc->strings);
    if (gc->strings) gc->strings->obj.marked = true;

    /* 4. Sweep unmarked objects */
    Obj **link = &gc->objects;
    while (*link) {
        Obj *curr = *link;
        if (!curr->marked) {
            *link = curr->next;
            free_obj(gc, curr);
        } else {
            curr->marked = false;
            link = &curr->next;
        }
    }

    size_t next = gc->bytes_allocated * GC_GROW_FACTOR;
    gc->next_gc = next < GC_INITIAL_THRESHOLD ? GC_INITIAL_THRESHOLD : next;
    gc->collections++;
    gc->gc_enabled = prev_enabled;
}

/* ---------- Hashing & Strings ---------- */

uint32_t say_hash_bytes(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static ObjString *intern_find(const ObjMap *tbl, const char *s, size_t len, uint32_t hash) {
    if (!tbl || tbl->cap == 0) return NULL;
    size_t mask = tbl->cap - 1;
    size_t idx = (size_t)hash & mask;
    for (;;) {
        const MapEntry *e = &tbl->entries[idx];
        if (!e->occupied) {
            if (!e->tombstone) return NULL;
        } else if (e->key->hash == hash && e->key->len == len &&
                   (len == 0 || memcmp(e->key->chars, s, len) == 0)) {
            return e->key;
        }
        idx = (idx + 1) & mask;
    }
}

static void intern_resize(ObjMap *tbl, size_t new_cap) {
    MapEntry *ne = (MapEntry *)say_xcalloc(new_cap, sizeof(MapEntry));
    size_t mask = new_cap - 1;
    size_t new_count = 0;
    for (size_t i = 0; i < tbl->cap; i++) {
        MapEntry *old = &tbl->entries[i];
        if (!old->occupied) continue;
        size_t idx = (size_t)old->key->hash & mask;
        while (ne[idx].occupied) idx = (idx + 1) & mask;
        ne[idx] = *old;
        ne[idx].tombstone = false;
        new_count++;
    }
    free(tbl->entries);
    tbl->entries = ne;
    tbl->cap = new_cap;
    tbl->count = new_count;
    tbl->used = new_count;
}

static void intern_insert(ObjMap *tbl, ObjString *str) {
    if ((double)(tbl->used + 1) > (double)tbl->cap * MAP_MAX_LOAD) {
        size_t nc = tbl->cap ? tbl->cap * 2 : 64;
        intern_resize(tbl, nc);
    }
    size_t mask = tbl->cap - 1;
    size_t idx = (size_t)str->hash & mask;
    for (;;) {
        MapEntry *e = &tbl->entries[idx];
        if (!e->occupied) {
            if (!e->tombstone) tbl->used++;
            e->key = str;
            e->val = val_nothing();
            e->occupied = true;
            e->tombstone = false;
            tbl->count++;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

ObjString *say_string_copy(SayVM *vm, const char *s, size_t len) {
    uint32_t h = say_hash_bytes(s, len);
    if (vm->gc.strings) {
        ObjString *found = intern_find(vm->gc.strings, s, len, h);
        if (found) return found;
    }
    ObjString *str = (ObjString *)gc_alloc_obj(vm, sizeof(ObjString) + len + 1, OBJ_STRING);
    str->len = len;
    str->hash = h;
    if (len > 0) memcpy(str->chars, s, len);
    str->chars[len] = '\0';

    if (vm->gc.strings) {
        say_gc_push_temp(&vm->gc, val_obj((Obj *)str));
        intern_insert(vm->gc.strings, str);
        say_gc_pop_temp(&vm->gc, 1);
    }
    return str;
}

ObjString *say_string_concat(SayVM *vm, ObjString *a, ObjString *b) {
    say_gc_push_temp(&vm->gc, val_obj((Obj *)a));
    say_gc_push_temp(&vm->gc, val_obj((Obj *)b));
    size_t total = a->len + b->len;
    char *buf = (char *)say_xmalloc(total + 1);
    if (a->len > 0) memcpy(buf, a->chars, a->len);
    if (b->len > 0) memcpy(buf + a->len, b->chars, b->len);
    buf[total] = '\0';
    ObjString *res = say_string_copy(vm, buf, total);
    free(buf);
    say_gc_pop_temp(&vm->gc, 2);
    return res;
}

/* ---------- Lists ---------- */

ObjList *say_list_new(SayVM *vm) {
    return (ObjList *)gc_alloc_obj(vm, sizeof(ObjList), OBJ_LIST);
}

void say_list_push(SayVM *vm, ObjList *list, Value v) {
    if (list->count == list->cap) {
        size_t old_cap = list->cap;
        size_t nc = old_cap ? old_cap * 2 : 8;
        list->items = (Value *)say_xrealloc(list->items, nc * sizeof(Value));
        list->cap = nc;
        vm->gc.bytes_allocated += (nc - old_cap) * sizeof(Value);
    }
    list->items[list->count++] = v;
}

/* ---------- Maps (open addressing + deterministic insertion order) ---------- */

ObjMap *say_map_new(SayVM *vm) {
    return (ObjMap *)gc_alloc_obj(vm, sizeof(ObjMap), OBJ_MAP);
}

static MapEntry *map_find_entry(const ObjMap *m, ObjString *key) {
    if (m->cap == 0) return NULL;
    size_t mask = m->cap - 1;
    size_t idx = (size_t)key->hash & mask;
    MapEntry *first_tomb = NULL;
    for (;;) {
        MapEntry *e = &m->entries[idx];
        if (!e->occupied) {
            if (!e->tombstone) return first_tomb ? first_tomb : e;
            if (!first_tomb) first_tomb = e;
        } else if (e->key == key ||
                   (e->key->hash == key->hash && e->key->len == key->len &&
                    (key->len == 0 || memcmp(e->key->chars, key->chars, key->len) == 0))) {
            return e;
        }
        idx = (idx + 1) & mask;
    }
}

static void map_resize(SayVM *vm, ObjMap *m, size_t new_cap) {
    MapEntry *ne = (MapEntry *)say_xcalloc(new_cap, sizeof(MapEntry));
    size_t mask = new_cap - 1;
    size_t new_count = 0;
    for (size_t i = 0; i < m->cap; i++) {
        MapEntry *old = &m->entries[i];
        if (!old->occupied) continue;
        size_t idx = (size_t)old->key->hash & mask;
        while (ne[idx].occupied) idx = (idx + 1) & mask;
        ne[idx] = *old;
        ne[idx].tombstone = false;
        new_count++;
    }
    size_t old_bytes = m->cap * sizeof(MapEntry);
    size_t new_bytes = new_cap * sizeof(MapEntry);
    free(m->entries);
    m->entries = ne;
    m->cap = new_cap;
    m->count = new_count;
    m->used = new_count;
    if (new_bytes >= old_bytes) vm->gc.bytes_allocated += new_bytes - old_bytes;
    else if (vm->gc.bytes_allocated >= old_bytes - new_bytes) vm->gc.bytes_allocated -= old_bytes - new_bytes;
}

bool say_map_get(const ObjMap *m, ObjString *key, Value *out) {
    if (!m || !key || m->count == 0) return false;
    MapEntry *e = map_find_entry(m, key);
    if (e && e->occupied) {
        if (out) *out = e->val;
        return true;
    }
    return false;
}

void say_map_set(SayVM *vm, ObjMap *m, ObjString *key, Value val) {
    say_gc_push_temp(&vm->gc, val_obj((Obj *)m));
    say_gc_push_temp(&vm->gc, val_obj((Obj *)key));
    say_gc_push_temp(&vm->gc, val);

    if ((double)(m->used + 1) > (double)m->cap * MAP_MAX_LOAD) {
        size_t nc = m->cap ? m->cap * 2 : 16;
        map_resize(vm, m, nc);
    }
    MapEntry *e = map_find_entry(m, key);
    bool is_new = !e->occupied;
    if (is_new) {
        if (!e->tombstone) m->used++;
        m->count++;
        if (m->order_count == m->order_cap) {
            size_t nc = m->order_cap ? m->order_cap * 2 : 16;
            m->order = (ObjString **)say_xrealloc(m->order, nc * sizeof(ObjString *));
            m->order_cap = nc;
        }
        m->order[m->order_count++] = key;
    }
    e->key = key;
    e->val = val;
    e->occupied = true;
    e->tombstone = false;

    say_gc_pop_temp(&vm->gc, 3);
}

bool say_map_delete(ObjMap *m, ObjString *key) {
    if (!m || !key || m->count == 0) return false;
    MapEntry *e = map_find_entry(m, key);
    if (!e || !e->occupied) return false;
    e->occupied = false;
    e->tombstone = true;
    e->key = NULL;
    e->val = val_nothing();
    m->count--;
    for (size_t i = 0; i < m->order_count; i++) {
        ObjString *k = m->order[i];
        if (k == key || (k->hash == key->hash && k->len == key->len &&
                         (key->len == 0 || memcmp(k->chars, key->chars, key->len) == 0))) {
            memmove(&m->order[i], &m->order[i + 1], (m->order_count - i - 1) * sizeof(ObjString *));
            m->order_count--;
            break;
        }
    }
    return true;
}

/* ---------- Functions, Blueprints & Instances ---------- */

ObjFunc *say_func_new(SayVM *vm, ObjString *name) {
    say_gc_push_temp(&vm->gc, name ? val_obj((Obj *)name) : val_nothing());
    ObjFunc *f = (ObjFunc *)gc_alloc_obj(vm, sizeof(ObjFunc), OBJ_FUNC);
    f->name = name;
    say_chunk_init(&f->chunk);
    say_gc_pop_temp(&vm->gc, 1);
    return f;
}

ObjBlueprint *say_blueprint_new(SayVM *vm, ObjString *name, ObjBlueprint *parent) {
    say_gc_push_temp(&vm->gc, name ? val_obj((Obj *)name) : val_nothing());
    say_gc_push_temp(&vm->gc, parent ? val_obj((Obj *)parent) : val_nothing());
    ObjBlueprint *bp = (ObjBlueprint *)gc_alloc_obj(vm, sizeof(ObjBlueprint), OBJ_BLUEPRINT);
    bp->name = name;
    bp->parent = parent;
    say_gc_push_temp(&vm->gc, val_obj((Obj *)bp));
    bp->methods = say_map_new(vm);
    say_gc_pop_temp(&vm->gc, 3);
    return bp;
}

ObjInstance *say_instance_new(SayVM *vm, ObjBlueprint *bp) {
    say_gc_push_temp(&vm->gc, val_obj((Obj *)bp));
    ObjInstance *inst = (ObjInstance *)gc_alloc_obj(vm, sizeof(ObjInstance), OBJ_INSTANCE);
    inst->bp = bp;
    say_gc_push_temp(&vm->gc, val_obj((Obj *)inst));
    inst->fields = say_map_new(vm);
    say_gc_pop_temp(&vm->gc, 2);
    return inst;
}

/* ---------- Value Semantics (matching Say 0.6.0 exactly) ---------- */

bool say_val_truthy(Value v) {
    switch (v.type) {
        case VAL_NOTHING: return false;
        case VAL_BOOL:    return v.as.b;
        case VAL_NUM:     return v.as.num != 0.0 && !isnan(v.as.num);
        case VAL_OBJ:
            if (!v.as.obj) return false;
            if (v.as.obj->type == OBJ_STRING) return ((ObjString *)v.as.obj)->len > 0;
            if (v.as.obj->type == OBJ_LIST)   return ((ObjList *)v.as.obj)->count > 0;
            if (v.as.obj->type == OBJ_MAP)    return ((ObjMap *)v.as.obj)->count > 0;
            return true;
    }
    return false;
}

bool say_val_equal(Value a, Value b) {
    if (a.type != b.type) return false;
    switch (a.type) {
        case VAL_NOTHING: return true;
        case VAL_BOOL:    return a.as.b == b.as.b;
        case VAL_NUM:     return fabs(a.as.num - b.as.num) < 1e-9;
        case VAL_OBJ:
            if (a.as.obj == b.as.obj) return true;
            if (!a.as.obj || !b.as.obj || a.as.obj->type != b.as.obj->type) return false;
            if (a.as.obj->type == OBJ_STRING) {
                ObjString *sa = as_string(a), *sb = as_string(b);
                return sa->len == sb->len && sa->hash == sb->hash &&
                       (sa->len == 0 || memcmp(sa->chars, sb->chars, sa->len) == 0);
            }
            if (a.as.obj->type == OBJ_LIST) {
                ObjList *la = as_list(a), *lb = as_list(b);
                if (la->count != lb->count) return false;
                for (size_t i = 0; i < la->count; i++) {
                    if (!say_val_equal(la->items[i], lb->items[i])) return false;
                }
                return true;
            }
            if (a.as.obj->type == OBJ_MAP) {
                ObjMap *ma = as_map(a), *mb = as_map(b);
                if (ma->count != mb->count) return false;
                for (size_t i = 0; i < ma->order_count; i++) {
                    ObjString *k = ma->order[i];
                    Value va, vb;
                    if (!say_map_get(ma, k, &va) || !say_map_get(mb, k, &vb)) return false;
                    if (!say_val_equal(va, vb)) return false;
                }
                return true;
            }
            return false;
    }
    return false;
}

bool say_val_same(Value a, Value b) {
    if (a.type != b.type) return false;
    if (a.type == VAL_OBJ) return a.as.obj == b.as.obj;
    return say_val_equal(a, b);
}

void say_num_to_buf(double n, char *buf, size_t sz) {
    if (isnan(n)) {
        snprintf(buf, sz, "NaN");
        return;
    }
    if (isinf(n)) {
        snprintf(buf, sz, "%s", n < 0 ? "-Infinity" : "Infinity");
        return;
    }
    if (n == 0.0) {
        snprintf(buf, sz, "0");
        return;
    }
    if (fabs(n) < 1e15 && fabs(n - floor(n + (n >= 0 ? 0.5 : -0.5))) < 1e-12) {
        snprintf(buf, sz, "%.0f", n);
        return;
    }
    snprintf(buf, sz, "%.10g", n);
}

static void val_to_str_inner(Value v, StrBuf *out, int depth, bool quote_strings) {
    if (depth > 32) {
        sb_append_s(out, "...");
        return;
    }
    switch (v.type) {
        case VAL_NOTHING:
            sb_append_s(out, "nothing");
            break;
        case VAL_BOOL:
            sb_append_s(out, v.as.b ? "yes" : "no");
            break;
        case VAL_NUM: {
            char nb[64];
            say_num_to_buf(v.as.num, nb, sizeof(nb));
            sb_append_s(out, nb);
            break;
        }
        case VAL_OBJ:
            if (!v.as.obj) {
                sb_append_s(out, "nothing");
                break;
            }
            switch (v.as.obj->type) {
                case OBJ_STRING: {
                    ObjString *s = as_string(v);
                    if (quote_strings) sb_append_c(out, '"');
                    sb_append_n(out, s->chars, s->len);
                    if (quote_strings) sb_append_c(out, '"');
                    break;
                }
                case OBJ_LIST: {
                    ObjList *l = as_list(v);
                    sb_append_c(out, '[');
                    for (size_t i = 0; i < l->count; i++) {
                        if (i > 0) sb_append_s(out, ", ");
                        val_to_str_inner(l->items[i], out, depth + 1, true);
                    }
                    sb_append_c(out, ']');
                    break;
                }
                case OBJ_MAP: {
                    ObjMap *m = as_map(v);
                    sb_append_c(out, '{');
                    size_t written = 0;
                    for (size_t i = 0; i < m->order_count; i++) {
                        ObjString *k = m->order[i];
                        Value val;
                        if (!say_map_get(m, k, &val)) continue;
                        if (written++ > 0) sb_append_s(out, ", ");
                        sb_append_c(out, '"');
                        sb_append_n(out, k->chars, k->len);
                        sb_append_s(out, "\": ");
                        val_to_str_inner(val, out, depth + 1, true);
                    }
                    sb_append_c(out, '}');
                    break;
                }
                case OBJ_FUNC: {
                    ObjFunc *f = as_func(v);
                    sb_append_s(out, "<task ");
                    if (f->name) sb_append_n(out, f->name->chars, f->name->len);
                    else sb_append_s(out, "<script>");
                    sb_append_c(out, '>');
                    break;
                }
                case OBJ_BLUEPRINT: {
                    ObjBlueprint *b = as_blueprint(v);
                    sb_append_s(out, "<blueprint ");
                    if (b->name) sb_append_n(out, b->name->chars, b->name->len);
                    sb_append_c(out, '>');
                    break;
                }
                case OBJ_INSTANCE: {
                    ObjInstance *inst = as_instance(v);
                    sb_append_c(out, '<');
                    if (inst->bp && inst->bp->name)
                        sb_append_n(out, inst->bp->name->chars, inst->bp->name->len);
                    else
                        sb_append_s(out, "object");
                    sb_append_c(out, '>');
                    break;
                }
            }
            break;
    }
}

void say_val_to_str(Value v, StrBuf *out, int depth) {
    val_to_str_inner(v, out, depth, false);
}
