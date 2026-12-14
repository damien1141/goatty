CC ?= gcc
VERSION ?= $(shell version=$$(git describe --tags --always --dirty 2>/dev/null) && printf '%s' "$${version#v}" || printf '%s' unknown)
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man

FONTDIR ?= $(DATADIR)/fonts/TTF

BIN = goatty
PKG_NAME = goatty

PKG_CFLAGS = $(shell pkg-config --cflags freetype2 fontconfig harfbuzz)
PKG_LIBS = $(shell pkg-config --libs freetype2 fontconfig harfbuzz) -lX11 -lXext -lutil -lm

# The Wayland protocol rules below are defined before 'all', so pin the
# default goal explicitly; otherwise 'make' would build xdg-shell.h and stop.
.DEFAULT_GOAL := all

# --- Optional native Wayland backend (auto-detected; X11-only otherwise) ---
WAYLAND_SCANNER := $(shell command -v wayland-scanner 2>/dev/null || echo /usr/sbin/wayland-scanner)
WAYLAND_XML ?= /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
PRIMARY_XML ?= /usr/share/wayland-protocols/unstable/primary-selection/primary-selection-unstable-v1.xml
HAVE_WAYLAND := $(shell pkg-config --exists wayland-client xkbcommon 2>/dev/null && test -f $(WAYLAND_XML) && echo 1)
ifeq ($(HAVE_WAYLAND),1)
  PKG_CFLAGS += $(shell pkg-config --cflags wayland-client xkbcommon) -DUSE_WAYLAND
  PKG_LIBS += $(shell pkg-config --libs wayland-client xkbcommon)
  WL_OBJS = xdg-shell.o
  WL_PRE = xdg-shell.h $(WL_OBJS)
  xdg-shell.h: $(WAYLAND_XML)
	$(WAYLAND_SCANNER) client-header < $< > $@
  xdg-shell.c: $(WAYLAND_XML)
	$(WAYLAND_SCANNER) private-code < $< > $@
  xdg-shell.o: xdg-shell.c xdg-shell.h
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -c xdg-shell.c -o $@
  # zwp_primary_selection (middle-click PRIMARY selection on Wayland); the
  # code degrades gracefully to clipboard-only when absent.
  HAVE_PRIMARY := $(shell test -f $(PRIMARY_XML) && echo 1)
  ifeq ($(HAVE_PRIMARY),1)
    PKG_CFLAGS += -DHAVE_PRIMARY_SELECTION
    WL_OBJS += primary-selection-unstable-v1.o
    WL_PRE += primary-selection-unstable-v1.h primary-selection-unstable-v1.c
    primary-selection-unstable-v1.h: $(PRIMARY_XML)
	$(WAYLAND_SCANNER) client-header < $< > $@
    primary-selection-unstable-v1.c: $(PRIMARY_XML)
	$(WAYLAND_SCANNER) private-code < $< > $@
    primary-selection-unstable-v1.o: primary-selection-unstable-v1.c primary-selection-unstable-v1.h
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -c primary-selection-unstable-v1.c -o $@
  endif
else
  WL_OBJS =
  WL_PRE =
endif

CFLAGS ?= -O2 -Wall -Wextra -pedantic
CPPFLAGS ?=
LDFLAGS ?=

all: $(BIN)

$(BIN): main.c $(WL_PRE)
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -DDATADIR=\"$(DATADIR)\" -DVERSION=\"$(VERSION)\" $(CPPFLAGS) $(LDFLAGS) main.c $(WL_OBJS) $(PKG_LIBS) -o $(BIN)

install: $(BIN)
	install -d $(DESTDIR)$(BINDIR)
	install -d $(DESTDIR)$(DATADIR)/applications
	install -d $(DESTDIR)$(MANDIR)/man1
	install -d $(DESTDIR)$(DATADIR)/$(PKG_NAME)
	install -d $(DESTDIR)$(DATADIR)/$(PKG_NAME)/fonts
	install -d $(DESTDIR)$(FONTDIR)
	install -m 755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)
	install -m 644 goatty.desktop $(DESTDIR)$(DATADIR)/applications/goatty.desktop
	install -m 644 goatty.1 $(DESTDIR)$(MANDIR)/man1/goatty.1
	install -m 644 fonts/JetBrainsMonoNerdFont-Regular.ttf $(DESTDIR)$(DATADIR)/$(PKG_NAME)/fonts/JetBrainsMonoNerdFont-Regular.ttf
	install -m 644 fonts/JetBrainsMonoNerdFont-Regular.ttf $(DESTDIR)$(FONTDIR)/JetBrainsMonoNerdFont-Regular.ttf
	install -m 644 config.example $(DESTDIR)$(DATADIR)/$(PKG_NAME)/config.example
	install -m 644 colors.example $(DESTDIR)$(DATADIR)/$(PKG_NAME)/colors.example
	install -d $(DESTDIR)$(DATADIR)/pixmaps
	install -m 644 icons/goatty.png $(DESTDIR)$(DATADIR)/pixmaps/goatty.png
	@for sz in 16x16 32x32 64x64 128x128 256x256 512x512; do \
		install -d $(DESTDIR)$(DATADIR)/icons/hicolor/$$sz/apps; \
		install -m 644 icons/$$sz/goatty.png $(DESTDIR)$(DATADIR)/icons/hicolor/$$sz/apps/goatty.png; \
	done
	@if [ -z "$(DESTDIR)" ] && command -v fc-cache >/dev/null 2>&1; then \
		echo "Updating font cache..."; \
		fc-cache -f $(FONTDIR) 2>/dev/null || true; \
	fi
	@if [ -z "$(DESTDIR)" ] && command -v gtk-update-icon-cache >/dev/null 2>&1; then \
		echo "Updating icon cache..."; \
		gtk-update-icon-cache -q $(DATADIR)/icons/hicolor 2>/dev/null || true; \
	fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(BIN)
	rm -f $(DESTDIR)$(DATADIR)/applications/goatty.desktop
	rm -f $(DESTDIR)$(MANDIR)/man1/goatty.1
	rm -f $(DESTDIR)$(DATADIR)/$(PKG_NAME)/fonts/JetBrainsMonoNerdFont-Regular.ttf
	rm -f $(DESTDIR)$(FONTDIR)/JetBrainsMonoNerdFont-Regular.ttf
	rm -f $(DESTDIR)$(DATADIR)/$(PKG_NAME)/config.example
	rm -f $(DESTDIR)$(DATADIR)/$(PKG_NAME)/colors.example
	rm -f $(DESTDIR)$(DATADIR)/pixmaps/goatty.png
	rm -f $(DESTDIR)$(DATADIR)/pixmaps/dwmterm.png
	@for sz in 16x16 32x32 64x64 128x128 256x256 512x512; do \
		rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/$$sz/apps/goatty.png; \
		rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/$$sz/apps/dwmterm.png; \
	done
	-rmdir $(DESTDIR)$(FONTDIR) 2>/dev/null
	-rmdir $(DESTDIR)$(DATADIR)/$(PKG_NAME)/fonts 2>/dev/null
	-rmdir $(DESTDIR)$(DATADIR)/$(PKG_NAME) 2>/dev/null
	@if [ -z "$(DESTDIR)" ] && command -v fc-cache >/dev/null 2>&1; then \
		echo "Updating font cache..."; \
		fc-cache -f $(FONTDIR) 2>/dev/null || true; \
	fi

test: test_terminal.c main.c $(WL_PRE)
	$(CC) $(CFLAGS) $(PKG_CFLAGS) -DDATADIR=\"$(DATADIR)\" -DVERSION=\"$(VERSION)\" $(CPPFLAGS) $(LDFLAGS) test_terminal.c $(WL_OBJS) $(PKG_LIBS) -o test_terminal
	./test_terminal
	@rm -f test_terminal

test-sanitize: test_terminal.c main.c $(WL_PRE)
	$(CC) $(CFLAGS) -fsanitize=address,undefined $(PKG_CFLAGS) -DDATADIR=\"$(DATADIR)\" -DVERSION=\"$(VERSION)\" $(CPPFLAGS) $(LDFLAGS) -fsanitize=address,undefined test_terminal.c $(WL_OBJS) $(PKG_LIBS) -o test_terminal
	./test_terminal
	@rm -f test_terminal

# Parser fuzzing: random + structured escape streams under ASan+UBSan.
# Usage: make fuzz [FUZZ_ITERS=20000] [FUZZ_SEED=1]
fuzz: fuzz_terminal.c main.c $(WL_PRE)
	$(CC) $(CFLAGS) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $(PKG_CFLAGS) -DDATADIR=\"$(DATADIR)\" -DVERSION=\"$(VERSION)\" $(CPPFLAGS) $(LDFLAGS) -fsanitize=address,undefined fuzz_terminal.c $(WL_OBJS) $(PKG_LIBS) -o fuzz_terminal
	./fuzz_terminal $(or $(FUZZ_ITERS),20000) $(or $(FUZZ_SEED),1)
	@rm -f fuzz_terminal

clean:
	rm -f -- $(BIN) miniterm test_terminal fuzz_terminal *.o xdg-shell.c xdg-shell.h primary-selection-unstable-v1.c primary-selection-unstable-v1.h
	rm -rf dist goatty-v*

dist:
	$(MAKE) clean
	mkdir -p dist/goatty-v$(VERSION)-linux-x86_64/fonts
	mkdir -p dist/goatty-v$(VERSION)-linux-x86_64/icons
	$(MAKE) $(BIN) CFLAGS="-O3 -Wall -Wextra -pedantic" LDFLAGS="-s"
	cp $(BIN) dist/goatty-v$(VERSION)-linux-x86_64/
	cp goatty.desktop dist/goatty-v$(VERSION)-linux-x86_64/
	cp goatty.1 dist/goatty-v$(VERSION)-linux-x86_64/
	cp fonts/JetBrainsMonoNerdFont-Regular.ttf dist/goatty-v$(VERSION)-linux-x86_64/fonts/
	cp -r icons/* dist/goatty-v$(VERSION)-linux-x86_64/icons/
	cp LICENSE dist/goatty-v$(VERSION)-linux-x86_64/
	cp README.md dist/goatty-v$(VERSION)-linux-x86_64/
	cp config.example dist/goatty-v$(VERSION)-linux-x86_64/
	cp colors.example dist/goatty-v$(VERSION)-linux-x86_64/
	cp scripts/dist-install.sh dist/goatty-v$(VERSION)-linux-x86_64/install.sh
	cp scripts/dist-uninstall.sh dist/goatty-v$(VERSION)-linux-x86_64/uninstall.sh
	chmod 755 dist/goatty-v$(VERSION)-linux-x86_64/$(BIN)
	chmod 755 dist/goatty-v$(VERSION)-linux-x86_64/install.sh
	chmod 755 dist/goatty-v$(VERSION)-linux-x86_64/uninstall.sh
	cd dist && tar -czvf goatty-v$(VERSION)-linux-x86_64.tar.gz goatty-v$(VERSION)-linux-x86_64
	cd dist && sha256sum goatty-v$(VERSION)-linux-x86_64.tar.gz > goatty-v$(VERSION)-linux-x86_64.tar.gz.sha256
	rm -rf dist/goatty-v$(VERSION)-linux-x86_64
	@printf "Distribution package built:\n"
	@ls -lh dist/goatty-v$(VERSION)-linux-x86_64.tar.gz

.PHONY: all install uninstall test dist clean