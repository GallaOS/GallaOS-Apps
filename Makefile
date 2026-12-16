# GallaOS-Ketchup: native build for a PC / the device. The image build uses xplorer/buildroot instead.
CC      ?= cc
CFLAGS  ?= -O2 -Wall -ffunction-sections -fdata-sections
MZ_FLAGS := -DMINIZ_NO_ARCHIVE_WRITING_APIS -DMINIZ_NO_ZLIB_APIS
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null || sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null || sdl2-config --libs 2>/dev/null)
PREFIX  ?= /usr

all: build/galla-xplorer

build/galla-xplorer: xplorer/src/galla-xplorer.c xplorer/src/mustard-pixel.h xplorer/src/miniz.h build/miniz.o
	@mkdir -p build
	$(CC) $(CFLAGS) $(MZ_FLAGS) $(SDL_CFLAGS) -Ixplorer/src -o $@ xplorer/src/galla-xplorer.c build/miniz.o $(SDL_LIBS) -lm -Wl,--gc-sections

# zip reading (vendored miniz, MIT): built without the writer and the zlib-style API
build/miniz.o: xplorer/src/miniz.c xplorer/src/miniz.h
	@mkdir -p build
	$(CC) $(CFLAGS) -w $(MZ_FLAGS) -c -o $@ xplorer/src/miniz.c

test:
	sh tests/run.sh build/test

install: all
	install -D -m 0755 build/galla-xplorer $(DESTDIR)$(PREFIX)/bin/galla-xplorer
	install -D -m 0755 xplorer/galla-xplorer.sh "$(DESTDIR)$(PREFIX)/share/galla/apps/Galla Xplorer.sh"

clean:
	rm -rf build
.PHONY: all test install clean
