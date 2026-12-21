#ifndef SAY_STDLIB_H
#define SAY_STDLIB_H

#include "say_vm.h"

/* Extended stdlib builtins (JSON, files, db, regex, crypto, stats, safe solve, input, env).
 * Sets *handled = true if name matched a stdlib builtin. Returns false only on fatal runtime error. */
bool say_stdlib_builtin(SayVM *vm, ObjString *name, Value *args, int argc,
                        SourceSpan span, Value *out_res, bool *handled);

/* Extended stdlib commands (save, append, delete file, make folder, db insert/delete,
 * turtle *, chart bar, build screen, log). Returns true on success. */
bool say_stdlib_cmd(SayVM *vm, ObjString *name, Value *args, int argc, SourceSpan span);

/* HTTP server (routes registered via OP_ROUTE, served via OP_SERVE) */
bool say_http_serve(SayVM *vm, int port, int max_reqs, SourceSpan span);

/* Safe sandbox permission checks */
bool say_sandbox_read_allowed(SayVM *vm, const char *path);
bool say_sandbox_can_read(SayVM *vm, SourceSpan span, const char *what, const char *path);
bool say_sandbox_can_write(SayVM *vm, SourceSpan span, const char *what, const char *path);
bool say_sandbox_can_env(SayVM *vm, SourceSpan span, const char *name);
bool say_sandbox_can_net(SayVM *vm, SourceSpan span, const char *what);

#endif /* SAY_STDLIB_H */
