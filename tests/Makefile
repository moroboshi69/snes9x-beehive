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
	rm -f overclock_test overclock_test.exe beehive_test beehive_test.exe

.PHONY: all check clean
