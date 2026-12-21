#ifndef SAY_ERROR_H
#define SAY_ERROR_H

#include "say_common.h"

/* Registered source file for Error Coach line & caret display */
typedef struct {
    char   *name;
    char   *source;
    size_t  len;
} SourceFile;

typedef struct {
    SourceFile *files;
    size_t      file_count;
    size_t      file_cap;
    bool        had_error;
    bool        suppress_output; /* true inside fuzzing or try blocks */
    char        last_error[512];
} ErrorContext;

void     say_err_init(ErrorContext *ctx);
void     say_err_free(ErrorContext *ctx);
uint16_t say_err_add_file(ErrorContext *ctx, const char *name, const char *source, size_t len);
void     say_err_report(ErrorContext *ctx, SourceSpan span, const char *msg, const char *hint);
void     say_err_reset(ErrorContext *ctx);

#endif /* SAY_ERROR_H */
