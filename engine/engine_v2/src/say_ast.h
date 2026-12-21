#ifndef SAY_AST_H
#define SAY_AST_H

#include "say_common.h"

/* Bump-pointer arena for AST nodes (freed in one pass after compilation) */
typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t             cap;
    size_t             used;
    unsigned char      data[];
} ArenaBlock;

typedef struct {
    ArenaBlock *head;
    size_t      default_block_size;
    size_t      total_bytes;
} SayArena;

void  say_arena_init(SayArena *a, size_t default_block_size);
void *say_arena_alloc(SayArena *a, size_t size);
char *say_arena_strdup_n(SayArena *a, const char *s, size_t len);
void  say_arena_free(SayArena *a);

/* Generic dynamic slice stored inside AST nodes (pointers live in arena) */
typedef struct Expr Expr;
typedef struct Stmt Stmt;

typedef struct {
    const char *name;
    size_t      name_len;
    Expr       *default_val; /* may be NULL */
    const char *type_ann;    /* optional, may be NULL */
    size_t      type_ann_len;
    SourceSpan  span;
} AstParam;

typedef struct {
    Expr      *key;          /* EXPR_LITERAL string for map literal keys */
    Expr      *value;
    SourceSpan span;
} AstMapEntry;

typedef enum {
    EXPR_NOTHING = 0,
    EXPR_BOOL,
    EXPR_NUMBER,
    EXPR_STRING,
    EXPR_INTERP,      /* double-quoted string with {expr} interpolations */
    EXPR_VAR,
    EXPR_LIST,
    EXPR_MAP,
    EXPR_UNARY,       /* -, not, bit not, ~ */
    EXPR_BINARY,      /* +, -, *, /, mod, power, whole divide, bitwise, cmp, and/or, in, matches, secure equals */
    EXPR_TERNARY,     /* then_expr if cond otherwise else_expr */
    EXPR_POSTFIX,     /* is nothing, is empty */
    EXPR_INDEX,       /* base[index] */
    EXPR_SLICE,       /* base[start..end] */
    EXPR_MEMBER,      /* base.name */
    EXPR_CALL,        /* callee(args...) */
    EXPR_NEW,         /* new Blueprint(args...) */
    EXPR_BUILTIN      /* prefix stdlib expression (e.g. length of x, to json x, split x by y) */
} ExprKind;

struct Expr {
    ExprKind   kind;
    SourceSpan span;
    union {
        bool   bool_val;
        double num_val;
        struct {
            const char *chars;
            size_t      len;
        } str;
        struct {
            Expr  **parts;
            size_t  count;
        } interp;
        struct {
            const char *name;
            size_t      len;
        } var;
        struct {
            Expr  **items;
            size_t  count;
        } list;
        struct {
            AstMapEntry *entries;
            size_t       count;
        } map;
        struct {
            const char *op;
            Expr       *right;
        } unary;
        struct {
            const char *op;
            Expr       *left;
            Expr       *right;
        } binary;
        struct {
            Expr *then_expr;
            Expr *cond;
            Expr *else_expr;
        } ternary;
        struct {
            const char *op;
            Expr       *target;
        } postfix;
        struct {
            Expr *base;
            Expr *index;
        } index;
        struct {
            Expr *base;
            Expr *start;
            Expr *end;
        } slice;
        struct {
            Expr       *base;
            const char *name;
            size_t      name_len;
        } member;
        struct {
            Expr   *callee;
            Expr  **args;
            size_t  arg_count;
        } call;
        struct {
            const char *class_name;
            size_t      class_len;
            Expr      **args;
            size_t      arg_count;
        } new_obj;
        struct {
            const char *name;
            Expr      **args;
            size_t      arg_count;
        } builtin;
    } as;
};

typedef struct {
    Expr  *value;
    Stmt **body;
    size_t body_count;
    SourceSpan span;
} AstMatchCase;

typedef struct {
    Expr  *cond;
    Stmt **body;
    size_t body_count;
    SourceSpan span;
} AstIfBranch;

typedef enum {
    STMT_SET = 0,     /* set target = value  (or target += value) */
    STMT_KEEP,        /* keep name = value */
    STMT_SHOW,        /* show expr */
    STMT_EXPR,        /* bare expression statement (e.g. p.birthday()) */
    STMT_IF,          /* if / otherwise if / otherwise */
    STMT_MATCH,       /* match expr: case ...: otherwise: */
    STMT_REPEAT,      /* repeat N times: */
    STMT_WHILE,       /* while cond: */
    STMT_FOR_EACH,    /* for each var in iter: */
    STMT_STOP,        /* stop */
    STMT_SKIP,        /* skip */
    STMT_NOOP,        /* do nothing / pass */
    STMT_TASK_DEF,    /* define task name(params) [-> type]: */
    STMT_RETURN,      /* give back [expr] */
    STMT_BLUEPRINT,   /* define blueprint Name(params) [from Parent]: */
    STMT_TRY,         /* try: ... if it fails [as var]: ... [always: ...] */
    STMT_FAIL,        /* fail expr */
    STMT_USE,         /* use "path" */
    STMT_CHECK,       /* check expr */
    STMT_LIST_ADD,    /* add expr to target */
    STMT_LIST_REMOVE, /* remove expr from target */
    STMT_CLEAR,       /* clear target */
    STMT_ROUTE,       /* on get/post path: */
    STMT_SERVE,       /* serve on port N [max M] */
    STMT_CMD          /* stdlib statement (save, append, delete file, make folder, db insert/delete, turtle, chart bar, build screen, log) */
} StmtKind;

struct Stmt {
    StmtKind   kind;
    SourceSpan span;
    union {
        struct {
            Expr       *target; /* EXPR_VAR or EXPR_MEMBER or EXPR_INDEX */
            const char *op;     /* "=", "+=", "-=", "*=", "/=" */
            const char *type_ann;     /* optional */
            size_t      type_ann_len;
            Expr       *value;
        } set;
        struct {
            const char *name;
            size_t      name_len;
            const char *type_ann;     /* optional */
            size_t      type_ann_len;
            Expr       *value;
        } keep;
        struct {
            Expr *value;
        } expr_stmt;
        struct {
            AstIfBranch *branches;
            size_t       branch_count;
            Stmt       **else_body;
            size_t       else_count;
        } if_stmt;
        struct {
            Expr         *subject;
            AstMatchCase *cases;
            size_t        case_count;
            Stmt        **else_body;
            size_t        else_count;
        } match_stmt;
        struct {
            Expr  *count;
            Stmt **body;
            size_t body_count;
        } repeat_stmt;
        struct {
            Expr  *cond;
            Stmt **body;
            size_t body_count;
        } while_stmt;
        struct {
            const char *var_name;
            size_t      var_len;
            Expr       *iter;
            Stmt      **body;
            size_t      body_count;
        } for_each;
        struct {
            const char *name;
            size_t      name_len;
            AstParam   *params;
            size_t      param_count;
            const char *ret_type; /* optional */
            size_t      ret_type_len;
            Stmt      **body;
            size_t      body_count;
        } task_def;
        struct {
            Expr *value; /* may be NULL */
        } ret;
        struct {
            const char *name;
            size_t      name_len;
            AstParam   *params;
            size_t      param_count;
            const char *parent_name; /* optional */
            size_t      parent_len;
            Stmt      **methods;     /* STMT_TASK_DEF entries */
            size_t      method_count;
        } blueprint;
        struct {
            Stmt      **try_body;
            size_t      try_count;
            const char *err_var;     /* optional (if it fails as err) */
            size_t      err_var_len;
            Stmt      **fail_body;
            size_t      fail_count;
            Stmt      **always_body; /* optional */
            size_t      always_count;
        } try_stmt;
        struct {
            Expr *value;
            Expr *target;
        } list_op;
        struct {
            const char *method; /* "GET" or "POST" */
            Expr       *path;
            Stmt      **body;
            size_t      body_count;
        } route;
        struct {
            Expr *port;
            Expr *max_reqs; /* optional */
        } serve;
        struct {
            const char *name;
            Expr      **args;
            size_t      arg_count;
        } cmd;
    } as;
};

typedef struct {
    SayArena arena;
    Stmt   **stmts;
    size_t   count;
} AstProgram;

void say_ast_program_free(AstProgram *prog);
void say_ast_print(const AstProgram *prog, FILE *out);

#endif /* SAY_AST_H */
