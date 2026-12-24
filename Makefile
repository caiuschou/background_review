# Linux/macOS; on Windows use build.cmd. The .exe name is kept so hooks.json is the same on every platform.
#   make ARCH="-arch arm64 -arch x86_64"     universal macOS binary
CC ?= cc
CFLAGS ?= -O2
WARN ?= -Wall -Wextra
ARCH ?=
SRC = src/main.c src/changes.c src/library.c src/merge.c src/review.c src/json.c src/util.c src/platform_posix.c

plugin/bin/bgreview.exe: $(SRC) $(wildcard src/*.h)
	mkdir -p plugin/bin
	$(CC) -std=gnu11 $(ARCH) $(CFLAGS) $(WARN) $(LDFLAGS) -o $@ $(SRC)

test: plugin/bin/bgreview.exe
	node tests/run.js

clean:
	rm -f plugin/bin/bgreview.exe
.PHONY: test clean
