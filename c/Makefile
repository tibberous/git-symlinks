# ================================================================
#  File:       Makefile
#  Tool:       git-symlinks (C port)
#  Coded by:   Claude Opus 4.7
#  Copyright:  2026 Trenton Tompkins
#  Email:      TrentTompkins@gmail.com
#  Web:        trentontompkins.com  ·  tristate.digital
#  GitHub:     github.com/tibberous/git-symlinks
#  Phone:      (724) 431-5207
# ================================================================
#
#  Hand-written Makefile (deliberately NOT CMake): git itself builds
#  with Make + C, so this signals "this fits your world" to git devs.
#
#  Build:   make
#  Clean:   make clean
#
#  Links zlib (-lz). On Windows via MSYS2 UCRT64, zlib headers live in
#  /c/msys64/ucrt64/include and the lib resolves with -lz. If your zlib
#  is elsewhere, override ZLIB_PREFIX:
#
#      make ZLIB_PREFIX=/usr/local
#
#  Rename the output binary with:
#
#      make NAME=git-symlinks
#
CC      ?= gcc
NAME    ?= git-symlinks-c
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra
LDFLAGS ?=
LDLIBS  ?= -lz

# Optional zlib prefix (e.g. MSYS2 UCRT64 = /c/msys64/ucrt64).
ZLIB_PREFIX ?=
ifneq ($(ZLIB_PREFIX),)
  CFLAGS  += -I$(ZLIB_PREFIX)/include
  LDFLAGS += -L$(ZLIB_PREFIX)/lib
endif

# On Windows, the binary needs an .exe suffix.
ifeq ($(OS),Windows_NT)
  EXE = .exe
else
  EXE =
endif

BIN     = $(NAME)$(EXE)
SRCS    = main.c tar.c sha256.c
OBJS    = $(SRCS:.c=.o)
HEADERS = tar.h sha256.h

.PHONY: all clean

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(BIN)
