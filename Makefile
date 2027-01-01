CC ?= cc
AR ?= ar
# Install layout (GNU-ish, per-user by default): binaries in $(bindir),
# the film library, print stocks and web page under $(datadir), man pages
# in $(mandir). 'make install PREFIX=/usr/local' for a system-wide one.
PREFIX ?= $(HOME)/.local
bindir ?= $(PREFIX)/bin
datadir ?= $(PREFIX)/share/polajuice
mandir ?= $(PREFIX)/share/man/man1
bashcompdir ?= $(PREFIX)/share/bash-completion/completions
zshcompdir ?= $(PREFIX)/share/zsh/site-functions
includedir ?= $(PREFIX)/include
libdir ?= $(PREFIX)/lib
CPPFLAGS ?= -Iinclude -Isrc/cli -Isrc/core -Ithird_party
# the binaries know the install's datadir as the last place to look for
# assets (after $POLAJUICE_*, the source tree and ~/.local/share/polajuice)
CPPFLAGS += -DPOLAJUICE_DATADIR=\"$(datadir)\"
CFLAGS ?= -O3 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -pthread
# Auto header dependencies (picked up by the built-in .c -> .o rule).
# Without them, editing internal.h leaves stale objects compiled against a
# different PjPreset layout, which manifests as garbage at runtime.
CFLAGS += -MMD -MP
LDLIBS += -lm -pthread
# macOS hides XSI extensions (_SC_NPROCESSORS_ONLN, strdup's friends) once a
# file asks for strict POSIX; ask for the Darwin superset everywhere
ifeq ($(shell uname -s),Darwin)
CPPFLAGS += -D_DARWIN_C_SOURCE
endif

CORE_SRC = src/core/image.c src/core/image_io.c src/core/lut3d.c src/core/presets.c src/core/pipeline.c src/core/parallel.c src/core/jpegenc.c src/core/recipe.c src/core/rawdec.c src/core/lensdb.c src/core/glass.c src/core/stb_impl.c
CORE_OBJ = $(CORE_SRC:.c=.o)
CLI_OBJ = src/cli/filmlib.o src/cli/recipe.o src/cli/look.o src/cli/serve.o src/cli/heic.o src/cli/dtstyle.o src/cli/curves.o
ALL_OBJ = $(CORE_OBJ) src/cli/main.o $(CLI_OBJ) src/movie/superjuice.o tests/test_core.o

.PHONY: all clean clean-wasm check check-wasm qt check-qt install-qt install install-files install-luts install-dev uninstall fetch-luts fetch-polaroid-lut wasm serve guide

all: polajuice superjuice libpolajuice.a

# third-party code compiles in its own TU with warnings off; ours stay strict
src/core/stb_impl.o: CFLAGS += -w

libpolajuice.a: $(CORE_OBJ)
	$(AR) rcs $@ $^

polajuice: src/cli/main.o $(CLI_OBJ) libpolajuice.a
	$(CC) $(CFLAGS) -o $@ src/cli/main.o $(CLI_OBJ) libpolajuice.a $(LDLIBS)

tests/test_core: tests/test_core.o libpolajuice.a
	$(CC) $(CFLAGS) -o $@ tests/test_core.o libpolajuice.a $(LDLIBS)

superjuice: src/movie/superjuice.o src/cli/filmlib.o src/cli/recipe.o libpolajuice.a
	$(CC) $(CFLAGS) -o $@ src/movie/superjuice.o src/cli/filmlib.o src/cli/recipe.o libpolajuice.a $(LDLIBS)

check: tests/test_core
	./tests/test_core
	sh scripts/test_compat.sh
	sh scripts/test_movie.sh
	sh scripts/test_threads.sh
	sh scripts/test_serve.sh
	sh scripts/test_install.sh
	python3 tools/build_guide.py --check

# The Qt front end: optional, built only on request ('make qt') and only
# where Qt's development files are (Qt 6, or Qt 5.15; found
# through pkg-config). One C++ file on the same library and the same look
# code as the command line. 'make check-qt' runs it without a display.
QT_PKG := $(shell pkg-config --exists Qt6Widgets 2>/dev/null && echo Qt6Widgets || { pkg-config --exists Qt5Widgets 2>/dev/null && echo Qt5Widgets; })
QT_MOC := $(shell if [ "$(QT_PKG)" = Qt6Widgets ]; then d=$$(pkg-config --variable=libexecdir Qt6Core 2>/dev/null); [ -x "$$d/moc" ] && echo "$$d/moc" || command -v moc-qt6 || command -v moc; \
                  elif [ "$(QT_PKG)" = Qt5Widgets ]; then d=$$(pkg-config --variable=host_bins Qt5Core 2>/dev/null); [ -x "$$d/moc" ] && echo "$$d/moc" || command -v moc-qt5 || command -v moc; fi)
CXX ?= c++
CXXFLAGS ?= -O2
QT_OBJ = src/cli/look.o src/cli/filmlib.o src/cli/recipe.o src/cli/heic.o

qt: polajuice-qt

polajuice-qt: src/qt/polajuice_qt.cpp $(QT_OBJ) libpolajuice.a
	@[ -n "$(QT_PKG)" ] && [ -n "$(QT_MOC)" ] || { echo "make qt: Qt's development files were not found (pkg-config Qt6Widgets or Qt5Widgets, and moc)."; \
	    echo "  Debian/Ubuntu: apt install qt6-base-dev    Fedora: dnf install qt6-qtbase-devel    macOS: brew install qt"; exit 1; }
	$(QT_MOC) src/qt/polajuice_qt.cpp -o src/qt/polajuice_qt.moc
	$(CXX) -std=c++17 -fPIC $(CXXFLAGS) $(CPPFLAGS) -Iinclude -Isrc/qt $$(pkg-config --cflags $(QT_PKG)) \
	    -o $@ src/qt/polajuice_qt.cpp $(QT_OBJ) libpolajuice.a $$(pkg-config --libs $(QT_PKG)) $(LDLIBS)

check-qt: polajuice-qt polajuice
	sh scripts/test_qt.sh

# 'make install-qt' after 'make install': the window, its man page and a
# desktop entry, so it is in the applications menu
install-qt: polajuice-qt
	mkdir -p $(DESTDIR)$(bindir) $(DESTDIR)$(mandir) $(DESTDIR)$(PREFIX)/share/applications
	install -m 755 polajuice-qt $(DESTDIR)$(bindir)/polajuice-qt
	sed "s/@VERSION@/$$(cat VERSION)/" docs/man/polajuice-qt.1 > $(DESTDIR)$(mandir)/polajuice-qt.1 && chmod 644 $(DESTDIR)$(mandir)/polajuice-qt.1
	install -m 644 scripts/polajuice-qt.desktop $(DESTDIR)$(PREFIX)/share/applications/polajuice-qt.desktop
	@echo "installed $(bindir)/polajuice-qt"

# The guide: docs/GUIDE.md is the text; every picture in it is rendered
# here by the command printed above it, the diagrams are drawn, and a
# headless Chrome prints docs/GUIDE.pdf (CHROME=/path/to/chrome if it is
# not found; without one, docs/GUIDE.html is left to print by hand).
guide: polajuice superjuice
	python3 tools/build_guide.py

# WebAssembly build via wasi-sdk (auto-downloaded to third_party/ on
# first run; see docs/WEB.md). 'make' builds native; 'make wasm' the
# browser engine; 'make check-wasm' verifies it under node.
wasm:
	sh scripts/build_web.sh

check-wasm:
	cd scripts && node test_wasm.mjs && node test_page.mjs && node test_page_dom.mjs && node test_workspace.mjs

# 'clean' deliberately keeps web/polajuice.wasm: release tarballs ship it
# prebuilt and release.sh runs 'make clean' before verifying it.
clean-wasm:
	$(RM) web/polajuice.wasm

# the workspace on the native engine; DIR= picks the folder to work in
serve: polajuice
	./polajuice serve $(DIR)

fetch-luts:
	sh scripts/fetch_luts.sh

fetch-polaroid-lut:
	curl -fsSL https://gmic.eu/color_presets/instant_consumer/clut/polaroid_px-680.zip -o polaroid_px-680.zip
	unzip -o polaroid_px-680.zip polaroid_px-680.cube
	$(RM) polaroid_px-680.zip

# ---- install ----------------------------------------------------------
# 'make install' puts polajuice, superjuice and super8ify on the PATH,
# the print stocks and the web page under $(datadir), the man pages
# under $(mandir), bash and zsh completions where those shells look
# (under $(PREFIX)/share; a per-user zsh needs the site-functions dir
# on its fpath), and fills $(datadir)/luts with the film library: a
# library already fetched into the source tree is copied, whatever is
# still missing is downloaded (scripts/fetch_luts.sh skips families it
# has). 'make install-files' is the same without the network; 'make
# uninstall' removes everything including the fetched library.
# Portable: BSD install (macOS) has no -D, so directories are made first.
install: install-files install-luts
	@echo "installed to $(bindir) (data in $(datadir), man pages in $(mandir))"
	@case ":$$PATH:" in *":$(bindir):"*) ;; *) echo "note: $(bindir) is not on your PATH" ;; esac

install-files: all
	mkdir -p $(DESTDIR)$(bindir) $(DESTDIR)$(datadir)/prints $(DESTDIR)$(datadir)/web $(DESTDIR)$(mandir)
	install -m 755 polajuice $(DESTDIR)$(bindir)/polajuice
	install -m 755 superjuice $(DESTDIR)$(bindir)/superjuice
	install -m 755 scripts/super8ify.sh $(DESTDIR)$(bindir)/super8ify
	for f in data/prints/*.cube data/prints/README.md; do install -m 644 $$f $(DESTDIR)$(datadir)/prints/; done
	install -m 644 web/index.html web/engine.js $(DESTDIR)$(datadir)/web/
	[ ! -f web/polajuice.wasm ] || install -m 644 web/polajuice.wasm $(DESTDIR)$(datadir)/web/
	cp -R web/samples web/vendor $(DESTDIR)$(datadir)/web/
	mkdir -p $(DESTDIR)$(datadir)/doc
	install -m 644 docs/GUIDE.md $(DESTDIR)$(datadir)/doc/
	[ ! -f docs/GUIDE.pdf ] || install -m 644 docs/GUIDE.pdf $(DESTDIR)$(datadir)/doc/
	cp -R docs/guide $(DESTDIR)$(datadir)/doc/
	for m in polajuice superjuice super8ify; do \
	    sed "s/@VERSION@/$$(cat VERSION)/" docs/man/$$m.1 > $(DESTDIR)$(mandir)/$$m.1 && chmod 644 $(DESTDIR)$(mandir)/$$m.1; done
	mkdir -p $(DESTDIR)$(bashcompdir) $(DESTDIR)$(zshcompdir)
	install -m 644 scripts/completions/polajuice.bash $(DESTDIR)$(bashcompdir)/polajuice
	ln -sf polajuice $(DESTDIR)$(bashcompdir)/superjuice
	install -m 644 scripts/completions/_polajuice $(DESTDIR)$(zshcompdir)/_polajuice

# the film library: copy what the source tree has, fetch the rest
install-luts:
	mkdir -p $(DESTDIR)$(datadir)/luts
	@if [ -d data/luts ]; then cp -R data/luts/. $(DESTDIR)$(datadir)/luts/; fi
	LUT_DIR=$(DESTDIR)$(datadir)/luts sh scripts/fetch_luts.sh

# the C library and header, for programs that link libpolajuice
install-dev: libpolajuice.a
	mkdir -p $(DESTDIR)$(includedir) $(DESTDIR)$(libdir)
	install -m 644 include/polajuice.h $(DESTDIR)$(includedir)/polajuice.h
	install -m 644 libpolajuice.a $(DESTDIR)$(libdir)/libpolajuice.a

uninstall:
	$(RM) $(DESTDIR)$(bindir)/polajuice $(DESTDIR)$(bindir)/superjuice $(DESTDIR)$(bindir)/super8ify
	$(RM) $(DESTDIR)$(mandir)/polajuice.1 $(DESTDIR)$(mandir)/superjuice.1 $(DESTDIR)$(mandir)/super8ify.1
	$(RM) $(DESTDIR)$(bashcompdir)/polajuice $(DESTDIR)$(bashcompdir)/superjuice $(DESTDIR)$(zshcompdir)/_polajuice
	$(RM) $(DESTDIR)$(includedir)/polajuice.h $(DESTDIR)$(libdir)/libpolajuice.a
	$(RM) $(DESTDIR)$(bindir)/polajuice-qt $(DESTDIR)$(mandir)/polajuice-qt.1 $(DESTDIR)$(PREFIX)/share/applications/polajuice-qt.desktop
	$(RM) -r $(DESTDIR)$(datadir)

clean:
	$(RM) $(ALL_OBJ) $(ALL_OBJ:.o=.d)
	$(RM) polajuice superjuice libpolajuice.a tests/test_core
	$(RM) polajuice-qt src/qt/polajuice_qt.moc

-include $(ALL_OBJ:.o=.d)
