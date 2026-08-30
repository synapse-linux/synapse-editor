# SPDX-License-Identifier: MIT
CC ?= cc
PKG_CONFIG ?= pkg-config
PYTHON ?= python3
PREFIX ?= /usr
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share
BUILD_DIR ?= build
VERSION := 0.1.0-alpha.5

BASE_CPPFLAGS = -D_FORTIFY_SOURCE=3 -DSYNAPSE_EDITOR_VERSION='"$(VERSION)"'
BASE_CFLAGS = -O2 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIE -march=x86-64 -mtune=generic
BASE_LDFLAGS = -Wl,-z,relro,-z,now -pie
PKGS = json-c libcrypto

CPPFLAGS ?=
CFLAGS ?=
LDFLAGS ?=
LDLIBS ?=
SOURCES = src/main.c src/editor.c src/file.c src/plan.c src/transaction.c
OBJECTS = $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
TARGET = $(BUILD_DIR)/synapse-editor
UNIT_TARGET = $(BUILD_DIR)/test-editor
REPRO_FLAGS = -ffile-prefix-map=$(abspath $(BUILD_DIR))=build \
	-fdebug-prefix-map=$(abspath $(BUILD_DIR))=build \
	-fmacro-prefix-map=$(abspath $(BUILD_DIR))=build \
	-ffile-prefix-map=$(CURDIR)=. -fdebug-prefix-map=$(CURDIR)=. -fmacro-prefix-map=$(CURDIR)=.

.PHONY: all clean test install
all: $(TARGET)

$(BUILD_DIR):
	install -d -m 0755 "$@"

$(BUILD_DIR)/%.o: src/%.c src/editor_internal.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(REPRO_FLAGS) \
		-I./src $(shell $(PKG_CONFIG) --cflags $(PKGS)) -c -o "$@" "$<"

$(TARGET): $(OBJECTS)
	$(CC) -o "$@" $(OBJECTS) $(BASE_LDFLAGS) $(LDFLAGS) \
		$(shell $(PKG_CONFIG) --libs $(PKGS)) $(LDLIBS)

$(UNIT_TARGET): tests/test_editor.c src/editor.c src/file.c src/editor_internal.h | $(BUILD_DIR)
	$(CC) $(BASE_CPPFLAGS) $(CPPFLAGS) $(BASE_CFLAGS) $(CFLAGS) $(REPRO_FLAGS) \
		-I./src $(shell $(PKG_CONFIG) --cflags libcrypto) \
		-o "$@" tests/test_editor.c src/editor.c src/file.c \
		$(BASE_LDFLAGS) $(LDFLAGS) $(shell $(PKG_CONFIG) --libs libcrypto) $(LDLIBS)

test: $(TARGET) $(UNIT_TARGET)
	"$(UNIT_TARGET)"
	./tests/run.sh "$(abspath $(TARGET))"
	$(PYTHON) tests/test_create_random.py "$(abspath $(TARGET))"
	$(PYTHON) tests/test_rename_random.py "$(abspath $(TARGET))"
	$(PYTHON) tests/test_attachment_random.py "$(abspath $(TARGET))"
	$(PYTHON) tests/test_backlink_random.py "$(abspath $(TARGET))"
	./tests/test_backlink_failure.sh "$(abspath $(TARGET))"

install: $(TARGET)
	install -D -m 0755 "$(TARGET)" "$(DESTDIR)$(BINDIR)/synapse-editor"
	install -D -m 0644 README.md "$(DESTDIR)$(DATADIR)/doc/synapse-editor/README.md"
	install -D -m 0644 CHANGELOG.md "$(DESTDIR)$(DATADIR)/doc/synapse-editor/CHANGELOG.md"
	install -D -m 0644 docs/architecture.md "$(DESTDIR)$(DATADIR)/doc/synapse-editor/architecture.md"
	install -D -m 0644 docs/json-contracts.md "$(DESTDIR)$(DATADIR)/doc/synapse-editor/json-contracts.md"
	install -D -m 0644 LICENSE "$(DESTDIR)$(DATADIR)/licenses/synapse-editor/LICENSE"

clean:
	rm -rf "$(BUILD_DIR)"
