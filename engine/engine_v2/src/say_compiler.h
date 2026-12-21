#ifndef SAY_COMPILER_H
#define SAY_COMPILER_H

#include "say_ast.h"
#include "say_vm.h"

/* Compiles an AST program into a top-level ObjFunc bytecode chunk.
 * Returns true on success, false on compile error (reported via err). */
bool say_compile(SayVM *vm, const AstProgram *prog, ErrorContext *err, ObjFunc **out_func);

#endif /* SAY_COMPILER_H */
