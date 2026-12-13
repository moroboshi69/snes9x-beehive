# Regression tests for the libretro core. "make check" builds them and
# runs them against CORE.

ifeq ($(shell uname -s 2>/dev/null),Darwin)
   CORE ?= ../libretro/snes9x_beehive_libretro.dylib
else
   CORE ?= ../libretro/snes9x_beehive_libretro.so
endif
CFLAGS ?= -O2
CFLAGS += -std=c89 -Wall -Wextra -Werror -Wdeclaration-after-statement -I../libretro

ifeq ($(OS),Windows_NT)
   EXE := .exe
else ifneq ($(findstring mingw,$(CC)),)
   EXE := .exe
else
   LIBS := -ldl
endif

TESTS := overclock_test$(EXE) beehive_test$(EXE)

all: $(TESTS)

beehive_test$(EXE): bh_vorbis_fixture.h

%$(EXE): %.c
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)

check: all
	./overclock_test$(EXE) $(CORE)
	./beehive_test$(EXE) $(CORE)
	sh check_symbols.sh ..

clean:
	rm -f overclock_test overclock_test.exe beehive_test beehive_test.exe fuzz_hive

.PHONY: all check clean

# Sanitizer-built fuzzer for the .hive reader (see fuzz_hive.c); not run by check.
FUZZ_SRC = ../beehive.c ../beehive_map.c ../json_min.c ../zipfile.c \
           ../beehive_zstd.c ../beehive_flac.c ../beehive_vorbis.c \
           $(wildcard ../libretro/libretro-common/*/*.c)
fuzz: fuzz_hive.c bh_vorbis_fixture.h
	$(CC) -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
	  -g -O1 -w -I.. -I../libretro -I../libretro/libretro-common/include \
	  -o fuzz_hive fuzz_hive.c $(FUZZ_SRC)

