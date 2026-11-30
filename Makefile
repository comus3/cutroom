# cutroom: a video-making toolbox for the terminal, in C (strict rules: strict.mk).
#   make / make check / make install PREFIX=... / make install-flat DEST=dir   (BUILD=dir for the objects)
HERE := $(dir $(realpath $(lastword $(MAKEFILE_LIST))))
include $(HERE)strict.mk

BUILD ?= $(HERE)build
DEST ?= $(HOME)/.local/lib/cutroom
PREFIX ?= /usr/local
DESTDIR ?=
LIBDIR := $(PREFIX)/lib/cutroom
CFLAGS := $(STRICT_CFLAGS) -I$(HERE)src -I$(HERE)tests $(shell pkg-config --cflags jansson ncursesw)
LIBS := $(shell pkg-config --libs jansson ncursesw) -lm

# every src/*.c but the program itself is a module; every tests/test_*.c is a test
MODULES := $(filter-out cutroom,$(patsubst $(HERE)src/%.c,%,$(wildcard $(HERE)src/*.c)))
PROGRAMS := cutroom
TESTS := $(patsubst $(HERE)tests/%.c,%,$(wildcard $(HERE)tests/test_*.c))

.PHONY: all check install install-flat clean
all: $(PROGRAMS:%=$(BUILD)/%)

$(BUILD) $(BUILD)/san:
	mkdir -p $@

$(BUILD)/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(PROGRAMS:%=$(BUILD)/%): $(BUILD)/%: $(BUILD)/%.o $(MODULES:%=$(BUILD)/%.o)
	$(CC) $(STRICT_LDFLAGS) $^ $(LIBS) -o $@

$(BUILD)/san/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) | $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN_FLAGS) -c $< -o $@
$(BUILD)/san/test_%: $(HERE)tests/test_%.c $(wildcard $(HERE)tests/*.h) $(MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(filter %.c %.o,$^) $(LIBS) -o $@

# the tests that need ffmpeg make their own tiny media in a scratch directory
check: $(TESTS:%=$(BUILD)/san/%)
	@for t in $(TESTS); do CUTROOM_ROOT=$(HERE) nice $(BUILD)/san/$$t || exit 1; done

# System install (packagers): the program in $(PREFIX)/lib/cutroom with its workers, a link in $(PREFIX)/bin.
#   make install PREFIX=/usr DESTDIR="$$pkgdir"
install: all
	install -D -m 755 -t $(DESTDIR)$(LIBDIR) $(BUILD)/cutroom
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(LIBDIR)/workers
	ln -sf ../lib/cutroom/cutroom $(DESTDIR)$(PREFIX)/bin/cutroom
	if [ -d $(HERE)workers ]; then cp -r $(HERE)workers/. $(DESTDIR)$(LIBDIR)/workers/; fi
	install -D -m 644 $(HERE)LICENSE $(DESTDIR)$(PREFIX)/share/licenses/cutroom/LICENSE
	install -D -m 644 -t $(DESTDIR)$(PREFIX)/share/doc/cutroom $(HERE)README.md

# Everything in one directory of your choice (a home directory install).
#   make install-flat DEST=~/.local/lib/cutroom
install-flat: all
	install -D -m 755 -t $(DEST) $(BUILD)/cutroom
	install -d $(DEST)/workers
	if [ -d $(HERE)workers ]; then cp -r $(HERE)workers/. $(DEST)/workers/; fi

clean:
	rm -rf $(BUILD)
