#ifndef SAY_TYPES_H
#define SAY_TYPES_H

#include "say_ast.h"
#include "say_error.h"

#define SAY_MAX_TYPE_DEPTH 32

typedef enum {
    TY_ANY = 0,     /* explicit `any` or unannotated dynamic value */
    TY_UNKNOWN,     /* inference placeholder before unification */
    TY_NOTHING,
    TY_BOOL,
    TY_NUMBER,
    TY_TEXT,
    TY_ERROR,
    TY_LIST,        /* list of elem */
    TY_MAP,         /* map of key to val */
    TY_MAYBE,       /* maybe inner (must be narrowed before use under --strict) */
    TY_RESULT,      /* ok or error (represents a task that can fail/unwind) */
    TY_FUNC,        /* task signature */
    TY_INSTANCE,    /* blueprint instance by name */
    TY_PARAM,       /* generic type parameter (single uppercase ASCII letter A-Z) */
    TY_UNION        /* inferred union of 2+ concrete types */
} TypeKind;

typedef struct SayType SayType;

struct SayType {
    TypeKind kind;
    union {
        struct {
            SayType *elem;
        } list;
        struct {
            SayType *key;
            SayType *val;
        } map;
        struct {
            SayType *inner;
        } maybe;
        struct {
            SayType *ok;   /* return value type when call succeeds */
        } result;
        struct {
            SayType **params;
            size_t    param_count;
            size_t    min_arity;
            SayType  *ret;
        } func;
        struct {
            const char *name;
            size_t      name_len;
        } named;           /* used by TY_INSTANCE and TY_PARAM */
        struct {
            SayType **members;
            size_t    count;
        } uni;
    } as;
};

/* Constructors (arena-allocated) */
SayType *say_type_prim(SayArena *a, TypeKind kind);
SayType *say_type_list(SayArena *a, SayType *elem);
SayType *say_type_map(SayArena *a, SayType *key, SayType *val);
SayType *say_type_maybe(SayArena *a, SayType *inner);
SayType *say_type_result(SayArena *a, SayType *ok);
SayType *say_type_param(SayArena *a, const char *name, size_t len);
SayType *say_type_named(SayArena *a, const char *name, size_t len);
SayType *say_type_func(SayArena *a, SayType **params, size_t param_count,
                       size_t min_arity, SayType *ret);
SayType *say_type_union(SayArena *a, SayType **members, size_t count);

/* Returns true if name is a single uppercase ASCII letter (A-Z) */
bool say_type_is_generic_param_name(const char *name, size_t len);

/* Parses a type expression string into a SayType tree in `a`.
 * Reports syntax/depth errors via `err` with `span`. */
bool say_type_parse_str(SayArena *a, const char *src, size_t len,
                        SourceSpan span, ErrorContext *err, SayType **out);

/* Pretty-prints a SayType in Say syntax (e.g. "list of maybe number"). */
void say_type_format(const SayType *t, StrBuf *out);

/* Structural equality and compatibility */
bool say_type_equal(const SayType *a, const SayType *b);
bool say_type_compatible(const SayType *expected, const SayType *actual, bool strict);

#endif /* SAY_TYPES_H */
