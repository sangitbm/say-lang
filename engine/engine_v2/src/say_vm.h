#ifndef SAY_VM_H
#define SAY_VM_H

#include "say_value.h"
#include "say_error.h"

#define SAY_DEFAULT_MAX_CALL_DEPTH 256
#define SAY_DEFAULT_STEP_LIMIT     10000000ULL

typedef struct {
    ObjFunc  *func;
    uint8_t  *ip;
    size_t    base_slot;
} CallFrame;

typedef struct {
    size_t    frame_depth;
    size_t    stack_top;
    uint8_t  *handler_ip;
    int32_t   err_slot; /* -1 discard, -2 push for global bind, >=0 local slot */
    ObjFunc  *func;     /* rooted so handler chunk stays live */
} TryHandler;

typedef struct {
    ObjString *method;
    ObjString *path;
    ObjFunc   *handler;
} HttpRoute;

typedef struct {
    double x, y, angle;
    char   color[64];
    bool   active;
    StrBuf svg;
} TurtleState;

struct SayVM {
    SayGC         gc;
    ErrorContext *err;

    /* Dynamic value stack */
    Value        *stack;
    size_t        stack_top;
    size_t        stack_cap;

    /* Dynamic call frame stack */
    CallFrame    *frames;
    size_t        frame_count;
    size_t        frame_cap;
    size_t        max_call_depth;

    /* Dynamic try-handler stack (rooted in GC) */
    TryHandler   *tries;
    size_t        try_count;
    size_t        try_cap;

    /* Globals and `keep` constant flags */
    ObjMap       *globals;
    ObjMap       *const_flags;

    /* Runtime error & sandbox controls */
    bool          has_runtime_err;
    ObjString    *last_runtime_err;
    Value         last_return;
    SourceSpan    last_span;
    bool          safe_mode;
    bool          allow_read;
    bool          allow_write;
    bool          allow_net;
    bool          allow_env;
    /* Scoped sandbox grants: --allow-read=<dir>, --allow-write=<dir>, --allow-env=<KEY> */
    char        **allow_read_dirs;
    size_t        allow_read_count;
    char        **allow_write_dirs;
    size_t        allow_write_count;
    char        **allow_env_keys;
    size_t        allow_env_count;
    /* `use "file.say"`: files already imported (each file is imported once) */
    char        **imported;
    size_t        imported_count;
    /* globals that exist before the script runs (hidden from `say step`) */
    size_t        step_hide_globals;
    /* `say step`: pause before each new source line */
    bool          step_mode;
    bool          step_quit;
    uint32_t      step_last_line;
    uint16_t      step_last_file;
    uint64_t      step_count;
    uint64_t      step_limit;

    /* Check test tracking */
    int           checks_passed;
    int           checks_failed;

    /* HTTP routes (rooted in GC) */
    HttpRoute    *routes;
    size_t        route_count;
    size_t        route_cap;

    /* Turtle graphics buffer */
    TurtleState   turtle;

    /* Streams (redirectable for tests) */
    FILE         *out;
    FILE         *in;

    /* CLI args */
    int           argc;
    char        **argv;
};

void say_vm_init(SayVM *vm, ErrorContext *err);
void say_vm_free(SayVM *vm);
void say_vm_add_grant(char ***list, size_t *count, const char *value);
void say_vm_mark_roots(SayVM *vm);
bool say_vm_exec(SayVM *vm, ObjFunc *script);
bool say_vm_call_handler(SayVM *vm, ObjFunc *handler, Value *out_ret);
bool say_vm_run_source(SayVM *vm, const char *filename, const char *source, size_t len);

/* Runtime error helper (respects active try handlers) */
void say_vm_runtime_error(SayVM *vm, SourceSpan span, const char *msg, const char *hint);

/* Stack helpers */
void  say_vm_push(SayVM *vm, Value v);
Value say_vm_pop(SayVM *vm);

#endif /* SAY_VM_H */
