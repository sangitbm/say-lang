#ifndef SAY_CHECK_H
#define SAY_CHECK_H

#include "say_types.h"
#include "say_ast.h"
#include "say_error.h"

#define SAY_CHECK_MAX_DIAGS 50
#define SAY_CHECK_MAX_FILES 64

typedef struct {
    bool strict;        /* true for `say check --strict` */
    bool json_out;      /* true for `say check --json` */
    bool print_diags;   /* true to emit Error Coach messages to stderr */
} SayCheckOptions;

typedef struct {
    SourceSpan  span;
    const char *file_name;
    const char *message;
    const char *hint;
    bool        is_error;
} SayDiag;

typedef enum {
    SYM_VAR = 0,
    SYM_CONST,
    SYM_TASK,
    SYM_BLUEPRINT,
    SYM_PARAM,
    SYM_FIELD,
    SYM_METHOD
} SaySymKind;

typedef struct {
    const char *name;
    size_t      name_len;
    SaySymKind  kind;
    SayType    *type;
    SourceSpan  decl_span;
    const char *file_name;
    bool        can_fail;
} SaySymbol;

typedef struct {
    SourceSpan span;
    size_t     sym_idx;
} SayRef;

typedef struct {
    SayArena    arena;
    SaySymbol  *symbols;
    size_t      sym_count;
    size_t      sym_cap;
    SayRef     *refs;
    size_t      ref_count;
    size_t      ref_cap;
    SayDiag    *diags;
    size_t      diag_count;
    size_t      diag_cap;
    size_t      error_count;
    size_t      warn_count;
    bool        ok;
} SayCheckResult;

/* Type-check an already-parsed program (and any `use`-imported files). */
bool say_check_program(const AstProgram *prog, const char *root_file,
                       ErrorContext *err, const SayCheckOptions *opts,
                       SayCheckResult *out);

/* Parse + type-check a file path (following `use` imports). */
bool say_check_file(const char *path, ErrorContext *err,
                    const SayCheckOptions *opts, SayCheckResult *out);

void say_check_result_free(SayCheckResult *res);

/* Emit collected diagnostics as JSON array (for `say check --json`). */
void say_check_print_diags_json(const SayCheckResult *res, FILE *out);

#endif /* SAY_CHECK_H */
