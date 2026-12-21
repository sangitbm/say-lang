#ifndef SAY_CHUNK_H
#define SAY_CHUNK_H

#include "say_value.h"

typedef enum {
    OP_CONST = 0,     /* u16 const_idx */
    OP_NOTHING,
    OP_TRUE,
    OP_FALSE,
    OP_POP,
    OP_DUP,

    /* Variables */
    OP_GET_LOCAL,     /* u16 slot */
    OP_SET_LOCAL,     /* u16 slot */
    OP_GET_GLOBAL,    /* u16 name_const */
    OP_DEF_GLOBAL,    /* u16 name_const */
    OP_DEF_CONST,     /* u16 name_const */
    OP_SET_GLOBAL,    /* u16 name_const */

    /* Collections & Objects */
    OP_BUILD_LIST,    /* u16 count */
    OP_BUILD_MAP,     /* u16 pair_count */
    OP_BUILD_STR,     /* u16 part_count */
    OP_INDEX_GET,
    OP_SLICE,
    OP_GET_PROP,      /* u16 name_const */
    OP_SET_PROP,      /* u16 name_const */
    OP_LIST_ADD,
    OP_LIST_REMOVE,
    OP_LIST_CLEAR,
    OP_NEW_INSTANCE,  /* u16 argc */
    OP_INVOKE_METHOD, /* u16 name_const, u16 argc */

    /* Unary & Binary Operators */
    OP_NEG,
    OP_NOT,
    OP_BIT_NOT,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_IDIV,
    OP_MOD,
    OP_POW,
    OP_BIT_AND,
    OP_BIT_OR,
    OP_BIT_XOR,
    OP_SHL,
    OP_SHR,
    OP_EQ,
    OP_NEQ,
    OP_LT,
    OP_LTE,
    OP_GT,
    OP_GTE,
    OP_SAME,
    OP_NOT_SAME,
    OP_IN,
    OP_NOT_IN,
    OP_IS_NOTHING,
    OP_IS_EMPTY,

    /* Control Flow */
    OP_JUMP,          /* u16 offset forward */
    OP_JUMP_IF_FALSE, /* u16 offset forward (pops condition) */
    OP_JUMP_IF_TRUE,  /* u16 offset forward (peeks? we pop via explicit patterns) */
    OP_LOOP,          /* u16 offset backward */

    /* Calls, Exceptions & Testing */
    OP_CALL,          /* u16 argc */
    OP_RETURN,
    OP_PUSH_TRY,      /* u16 fail_offset, u16 err_slot_or_ffff */
    OP_POP_TRY,
    OP_THROW,

    /* Built-ins & Statements */
    OP_SHOW,
    OP_CHECK,         /* u16 desc_const */
    OP_BUILTIN,       /* u16 name_const, u16 argc */
    OP_CMD,           /* u16 name_const, u16 argc */
    OP_ROUTE,         /* u16 method_const, u16 path_const, u16 func_const */
    OP_SERVE,         /* pops port, max_reqs */
    OP_HALT
} SayOp;

void   say_chunk_init(SayChunk *c);
void   say_chunk_free(SayChunk *c);
void   say_chunk_write_byte(SayChunk *c, uint8_t byte, SourceSpan span);
void   say_chunk_write_u16(SayChunk *c, uint16_t val, SourceSpan span);
size_t say_chunk_add_const(SayVM *vm, SayChunk *c, Value v);
void   say_chunk_patch_u16(SayChunk *c, size_t offset, uint16_t val);
void   say_chunk_disassemble(const SayChunk *c, const char *name, FILE *out);

#endif /* SAY_CHUNK_H */
