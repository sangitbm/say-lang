CC = gcc
CFLAGS = -O2 -std=c99 -Wall -Wextra

VM_SRCS = \
	engine_v2/src/say_error.c \
	engine_v2/src/say_lexer.c \
	engine_v2/src/say_ast.c \
	engine_v2/src/say_parser.c \
	engine_v2/src/say_types.c \
	engine_v2/src/say_check.c \
	engine_v2/src/say_value.c \
	engine_v2/src/say_chunk.c \
	engine_v2/src/say_compiler.c \
	engine_v2/src/say_vm.c \
	engine_v2/src/say_stdlib.c \
	engine_v2/src/say_http.c \
	engine_v2/src/main.c

LSP_SRCS = \
	engine_v2/src/say_error.c \
	engine_v2/src/say_lexer.c \
	engine_v2/src/say_ast.c \
	engine_v2/src/say_parser.c \
	engine_v2/src/say_types.c \
	engine_v2/src/say_check.c \
	engine_v2/lsp/say_lsp.c \
	engine_v2/lsp/lsp_main.c

ifeq ($(OS),Windows_NT)
    EXT = .exe
    LDFLAGS = -lm -lws2_32 -lbcrypt
else
    EXT =
    LDFLAGS = -lm
endif

say$(EXT): $(VM_SRCS)
	$(CC) $(CFLAGS) -Werror -o say$(EXT) $(VM_SRCS) $(LDFLAGS)

lsp: say-lsp$(EXT)

say-lsp$(EXT): $(LSP_SRCS)
	$(CC) $(CFLAGS) -Werror -o say-lsp$(EXT) $(LSP_SRCS)

say_old$(EXT): src/say.c
	$(CC) $(CFLAGS) -o say_old$(EXT) src/say.c $(LDFLAGS)

clean:
	rm -f say say.exe say_old say_old.exe say-lsp say-lsp.exe
