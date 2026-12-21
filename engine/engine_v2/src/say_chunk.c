#include "say_chunk.h"
#include "say_vm.h"

void say_chunk_init(SayChunk *c) {
    memset(c, 0, sizeof(*c));
}

void say_chunk_free(SayChunk *c) {
    free(c->code);
    free(c->spans);
    free(c->consts);
    memset(c, 0, sizeof(*c));
}

void say_chunk_write_byte(SayChunk *c, uint8_t byte, SourceSpan span) {
    if (c->count == c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 64;
        c->code = (uint8_t *)say_xrealloc(c->code, nc);
        c->spans = (SourceSpan *)say_xrealloc(c->spans, nc * sizeof(SourceSpan));
        c->cap = nc;
    }
    c->code[c->count] = byte;
    c->spans[c->count] = span;
    c->count++;
}

void say_chunk_write_u16(SayChunk *c, uint16_t val, SourceSpan span) {
    say_chunk_write_byte(c, (uint8_t)((val >> 8) & 0xFF), span);
    say_chunk_write_byte(c, (uint8_t)(val & 0xFF), span);
}

size_t say_chunk_add_const(SayVM *vm, SayChunk *c, Value v) {
    say_gc_push_temp(&vm->gc, v);
    if (c->const_count == c->const_cap) {
        size_t nc = c->const_cap ? c->const_cap * 2 : 16;
        c->consts = (Value *)say_xrealloc(c->consts, nc * sizeof(Value));
        c->const_cap = nc;
    }
    size_t idx = c->const_count++;
    c->consts[idx] = v;
    say_gc_pop_temp(&vm->gc, 1);
    return idx;
}

void say_chunk_patch_u16(SayChunk *c, size_t offset, uint16_t val) {
    c->code[offset]     = (uint8_t)((val >> 8) & 0xFF);
    c->code[offset + 1] = (uint8_t)(val & 0xFF);
}

static uint16_t rd_u16(const SayChunk *c, size_t off) {
    return (uint16_t)(((uint16_t)c->code[off] << 8) | c->code[off + 1]);
}

void say_chunk_disassemble(const SayChunk *c, const char *name, FILE *out) {
    fprintf(out, "== %s (%zu bytes, %zu consts) ==\n", name ? name : "<chunk>", c->count, c->const_count);
    size_t off = 0;
    while (off < c->count) {
        uint8_t op = c->code[off];
        SourceSpan sp = c->spans[off];
        fprintf(out, "%04zu %4u:%-3u ", off, sp.line, sp.col);
        off++;
        switch (op) {
            case OP_CONST:       fprintf(out, "OP_CONST %u\n", rd_u16(c, off)); off += 2; break;
            case OP_NOTHING:     fprintf(out, "OP_NOTHING\n"); break;
            case OP_TRUE:        fprintf(out, "OP_TRUE\n"); break;
            case OP_FALSE:       fprintf(out, "OP_FALSE\n"); break;
            case OP_POP:         fprintf(out, "OP_POP\n"); break;
            case OP_DUP:         fprintf(out, "OP_DUP\n"); break;
            case OP_GET_LOCAL:   fprintf(out, "OP_GET_LOCAL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_SET_LOCAL:   fprintf(out, "OP_SET_LOCAL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_GET_GLOBAL:  fprintf(out, "OP_GET_GLOBAL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_DEF_GLOBAL:  fprintf(out, "OP_DEF_GLOBAL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_DEF_CONST:   fprintf(out, "OP_DEF_CONST %u\n", rd_u16(c, off)); off += 2; break;
            case OP_SET_GLOBAL:  fprintf(out, "OP_SET_GLOBAL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_BUILD_LIST:  fprintf(out, "OP_BUILD_LIST %u\n", rd_u16(c, off)); off += 2; break;
            case OP_BUILD_MAP:   fprintf(out, "OP_BUILD_MAP %u\n", rd_u16(c, off)); off += 2; break;
            case OP_BUILD_STR:   fprintf(out, "OP_BUILD_STR %u\n", rd_u16(c, off)); off += 2; break;
            case OP_INDEX_GET:   fprintf(out, "OP_INDEX_GET\n"); break;
            case OP_SLICE:       fprintf(out, "OP_SLICE\n"); break;
            case OP_GET_PROP:    fprintf(out, "OP_GET_PROP %u\n", rd_u16(c, off)); off += 2; break;
            case OP_SET_PROP:    fprintf(out, "OP_SET_PROP %u\n", rd_u16(c, off)); off += 2; break;
            case OP_LIST_ADD:    fprintf(out, "OP_LIST_ADD\n"); break;
            case OP_LIST_REMOVE: fprintf(out, "OP_LIST_REMOVE\n"); break;
            case OP_LIST_CLEAR:  fprintf(out, "OP_LIST_CLEAR\n"); break;
            case OP_NEW_INSTANCE:fprintf(out, "OP_NEW_INSTANCE %u\n", rd_u16(c, off)); off += 2; break;
            case OP_INVOKE_METHOD: fprintf(out, "OP_INVOKE_METHOD %u %u\n", rd_u16(c, off), rd_u16(c, off + 2)); off += 4; break;
            case OP_NEG:         fprintf(out, "OP_NEG\n"); break;
            case OP_NOT:         fprintf(out, "OP_NOT\n"); break;
            case OP_BIT_NOT:     fprintf(out, "OP_BIT_NOT\n"); break;
            case OP_ADD:         fprintf(out, "OP_ADD\n"); break;
            case OP_SUB:         fprintf(out, "OP_SUB\n"); break;
            case OP_MUL:         fprintf(out, "OP_MUL\n"); break;
            case OP_DIV:         fprintf(out, "OP_DIV\n"); break;
            case OP_IDIV:        fprintf(out, "OP_IDIV\n"); break;
            case OP_MOD:         fprintf(out, "OP_MOD\n"); break;
            case OP_POW:         fprintf(out, "OP_POW\n"); break;
            case OP_BIT_AND:     fprintf(out, "OP_BIT_AND\n"); break;
            case OP_BIT_OR:      fprintf(out, "OP_BIT_OR\n"); break;
            case OP_BIT_XOR:     fprintf(out, "OP_BIT_XOR\n"); break;
            case OP_SHL:         fprintf(out, "OP_SHL\n"); break;
            case OP_SHR:         fprintf(out, "OP_SHR\n"); break;
            case OP_EQ:          fprintf(out, "OP_EQ\n"); break;
            case OP_NEQ:         fprintf(out, "OP_NEQ\n"); break;
            case OP_LT:          fprintf(out, "OP_LT\n"); break;
            case OP_LTE:         fprintf(out, "OP_LTE\n"); break;
            case OP_GT:          fprintf(out, "OP_GT\n"); break;
            case OP_GTE:         fprintf(out, "OP_GTE\n"); break;
            case OP_SAME:        fprintf(out, "OP_SAME\n"); break;
            case OP_NOT_SAME:    fprintf(out, "OP_NOT_SAME\n"); break;
            case OP_IN:          fprintf(out, "OP_IN\n"); break;
            case OP_NOT_IN:      fprintf(out, "OP_NOT_IN\n"); break;
            case OP_IS_NOTHING:  fprintf(out, "OP_IS_NOTHING\n"); break;
            case OP_IS_EMPTY:    fprintf(out, "OP_IS_EMPTY\n"); break;
            case OP_JUMP:        fprintf(out, "OP_JUMP +%u\n", rd_u16(c, off)); off += 2; break;
            case OP_JUMP_IF_FALSE: fprintf(out, "OP_JUMP_IF_FALSE +%u\n", rd_u16(c, off)); off += 2; break;
            case OP_JUMP_IF_TRUE:  fprintf(out, "OP_JUMP_IF_TRUE +%u\n", rd_u16(c, off)); off += 2; break;
            case OP_LOOP:        fprintf(out, "OP_LOOP -%u\n", rd_u16(c, off)); off += 2; break;
            case OP_CALL:        fprintf(out, "OP_CALL %u\n", rd_u16(c, off)); off += 2; break;
            case OP_RETURN:      fprintf(out, "OP_RETURN\n"); break;
            case OP_PUSH_TRY:    fprintf(out, "OP_PUSH_TRY +%u slot=%u\n", rd_u16(c, off), rd_u16(c, off + 2)); off += 4; break;
            case OP_POP_TRY:     fprintf(out, "OP_POP_TRY\n"); break;
            case OP_THROW:       fprintf(out, "OP_THROW\n"); break;
            case OP_SHOW:        fprintf(out, "OP_SHOW\n"); break;
            case OP_CHECK:       fprintf(out, "OP_CHECK %u\n", rd_u16(c, off)); off += 2; break;
            case OP_BUILTIN:     fprintf(out, "OP_BUILTIN %u %u\n", rd_u16(c, off), rd_u16(c, off + 2)); off += 4; break;
            case OP_CMD:         fprintf(out, "OP_CMD %u %u\n", rd_u16(c, off), rd_u16(c, off + 2)); off += 4; break;
            case OP_ROUTE:       fprintf(out, "OP_ROUTE %u %u %u\n", rd_u16(c, off), rd_u16(c, off + 2), rd_u16(c, off + 4)); off += 6; break;
            case OP_SERVE:       fprintf(out, "OP_SERVE\n"); break;
            case OP_HALT:        fprintf(out, "OP_HALT\n"); break;
            default:             fprintf(out, "OP_UNKNOWN(%u)\n", op); break;
        }
    }
}
