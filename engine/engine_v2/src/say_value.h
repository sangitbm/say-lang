#ifndef SAY_VALUE_H
#define SAY_VALUE_H

#include "say_common.h"

typedef struct SayVM SayVM;
typedef struct Obj Obj;
typedef struct ObjString ObjString;
typedef struct ObjList ObjList;
typedef struct ObjMap ObjMap;
typedef struct ObjFunc ObjFunc;
typedef struct ObjBlueprint ObjBlueprint;
typedef struct ObjInstance ObjInstance;

typedef enum {
    VAL_NOTHING = 0,
    VAL_BOOL,
    VAL_NUM,
    VAL_OBJ
} ValueType;

typedef struct {
    ValueType type;
    union {
        bool   b;
        double num;
        Obj   *obj;
    } as;
} Value;

static inline Value val_nothing(void) {
    Value v;
    v.type = VAL_NOTHING;
    v.as.num = 0;
    return v;
}

static inline Value val_bool(bool b) {
    Value v;
    v.type = VAL_BOOL;
    v.as.b = b;
    return v;
}

static inline Value val_num(double n) {
    Value v;
    v.type = VAL_NUM;
    v.as.num = n;
    return v;
}

static inline Value val_obj(Obj *o) {
    Value v;
    v.type = VAL_OBJ;
    v.as.obj = o;
    return v;
}

typedef enum {
    OBJ_STRING = 0,
    OBJ_LIST,
    OBJ_MAP,
    OBJ_FUNC,
    OBJ_BLUEPRINT,
    OBJ_INSTANCE
} ObjType;

struct Obj {
    ObjType type;
    bool    marked;
    Obj    *next;
};

struct ObjString {
    Obj      obj;
    size_t   len;
    uint32_t hash;
    char     chars[];
};

struct ObjList {
    Obj    obj;
    Value *items;
    size_t count;
    size_t cap;
    bool   is_const; /* locked list via `keep` */
};

typedef struct {
    ObjString *key;
    Value      val;
    bool       occupied;
    bool       tombstone;
} MapEntry;

struct ObjMap {
    Obj         obj;
    MapEntry   *entries;
    size_t      cap;
    size_t      count;
    size_t      used;      /* occupied + tombstones */
    ObjString **order;     /* insertion order for deterministic keys/JSON */
    size_t      order_count;
    size_t      order_cap;
};

/* Bytecode chunk embedded inside ObjFunc */
typedef struct {
    uint8_t    *code;
    SourceSpan *spans;
    size_t      count;
    size_t      cap;
    Value      *consts;
    size_t      const_count;
    size_t      const_cap;
} SayChunk;

struct ObjFunc {
    Obj         obj;
    ObjString  *name;
    SayChunk    chunk;
    int         arity;
    int         min_arity;
    ObjString **param_names;
    Value      *defaults;
    int         local_count;
};

struct ObjBlueprint {
    Obj           obj;
    ObjString    *name;
    ObjBlueprint *parent;
    ObjString    *parent_name;
    ObjString   **param_names;
    int           param_count;
    ObjMap       *methods;
};

struct ObjInstance {
    Obj           obj;
    ObjBlueprint *bp;
    ObjMap       *fields;
};

/* GC state (owned by SayVM) */
typedef struct {
    Obj    *objects;
    size_t  bytes_allocated;
    size_t  next_gc;
    Obj   **gray_stack;     /* iterative mark stack — zero C recursion */
    size_t  gray_count;
    size_t  gray_cap;
    ObjMap *strings;        /* weak intern table */
    Value  *temp_roots;     /* native function temporaries */
    size_t  temp_count;
    size_t  temp_cap;
    size_t  collections;
    bool    gc_enabled;
} SayGC;

static inline bool is_obj_type(Value v, ObjType t) {
    return v.type == VAL_OBJ && v.as.obj && v.as.obj->type == t;
}

static inline ObjString *as_string(Value v) { return (ObjString *)v.as.obj; }
static inline ObjList   *as_list(Value v)   { return (ObjList *)v.as.obj; }
static inline ObjMap    *as_map(Value v)    { return (ObjMap *)v.as.obj; }
static inline ObjFunc   *as_func(Value v)   { return (ObjFunc *)v.as.obj; }
static inline ObjBlueprint *as_blueprint(Value v) { return (ObjBlueprint *)v.as.obj; }
static inline ObjInstance  *as_instance(Value v)  { return (ObjInstance *)v.as.obj; }

/* GC & allocator API */
void say_gc_init(SayGC *gc);
void say_gc_free_all(SayGC *gc);
void say_gc_push_temp(SayGC *gc, Value v);
void say_gc_pop_temp(SayGC *gc, size_t n);
void say_gc_mark_obj(SayGC *gc, Obj *obj);
void say_gc_mark_value(SayGC *gc, Value v);
void say_gc_collect(SayVM *vm);

/* Object constructors (always root-safe) */
uint32_t      say_hash_bytes(const char *s, size_t len);
ObjString    *say_string_copy(SayVM *vm, const char *s, size_t len);
ObjString    *say_string_concat(SayVM *vm, ObjString *a, ObjString *b);
ObjList      *say_list_new(SayVM *vm);
void          say_list_push(SayVM *vm, ObjList *list, Value v);
ObjMap       *say_map_new(SayVM *vm);
bool          say_map_get(const ObjMap *m, ObjString *key, Value *out);
void          say_map_set(SayVM *vm, ObjMap *m, ObjString *key, Value val);
bool          say_map_delete(ObjMap *m, ObjString *key);
ObjFunc      *say_func_new(SayVM *vm, ObjString *name);
ObjBlueprint *say_blueprint_new(SayVM *vm, ObjString *name, ObjBlueprint *parent);
ObjInstance  *say_instance_new(SayVM *vm, ObjBlueprint *bp);

/* Value semantics matching Say 0.6.0 */
bool  say_val_truthy(Value v);
bool  say_val_equal(Value a, Value b);
bool  say_val_same(Value a, Value b);
void  say_val_to_str(Value v, StrBuf *out, int depth);
void  say_num_to_buf(double n, char *buf, size_t sz);

#endif /* SAY_VALUE_H */
