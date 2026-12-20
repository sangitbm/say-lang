CC=gcc
CFLAGS=-O2 -std=c99 -Wall -Wextra

ifeq ($(OS),Windows_NT)
LDLIBS=-lm -lws2_32
else
LDLIBS=-lm
endif

say: src/say.c
	$(CC) $(CFLAGS) -o say src/say.c $(LDLIBS)

clean:
	rm -f say say.exe
