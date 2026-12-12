VIM_BIN ?= vim
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic
COMPILE = $(CC) $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L -Isrc $(CFLAGS) $(WARNINGS)
BUILD = build

# Match the Lua package used by the local Vim.
VIM_LUA_PKG = lua5.5
VIM_LUA_VERSION = 5.5
LUA_CFLAGS = $$($(PKG_CONFIG) --cflags "$(VIM_LUA_PKG)")
LUA_LIBS = $$($(PKG_CONFIG) --libs "$(VIM_LUA_PKG)")

WIRE_SOURCES = src/network.c src/protocol.c
WIRE_HEADERS = src/network.h src/protocol.h
PLUGIN_SOURCES = src/plugin.c src/editor.c $(WIRE_SOURCES)
PLUGIN = $(BUILD)/vim/$(VIM_LUA_VERSION)/vimsync.so

.PHONY: all check-lua test
all: check-lua $(BUILD)/vimsync $(PLUGIN) $(BUILD)/src/document.o

# Run a Lua command so this also catches a missing dynamic Lua library.
check-lua:
	@lua=$$("$(VIM_BIN)" -Nu NONE -i NONE -es '+lua io.write("ok")' '+qa!' </dev/null 2>/dev/null); \
	if [ "$$lua" != ok ]; then \
		printf '%s\n' 'VimSync requires Vim with Lua support (+lua). Check with vim --version.' >&2; \
		exit 1; \
	fi
	@$(PKG_CONFIG) --exists "$(VIM_LUA_PKG)" || { \
		printf '%s\n' 'Install pkg-config and the $(VIM_LUA_PKG) development files.' >&2; \
		exit 1; \
	}

$(BUILD):
	mkdir -p "$@"

$(BUILD)/%.o: %.c
	@mkdir -p "$(@D)"
	$(COMPILE) -c "$<" -o "$@"

$(BUILD)/src/document.o: src/document.h

$(BUILD)/vimsync: src/launcher.c $(WIRE_SOURCES) $(WIRE_HEADERS)
	@mkdir -p "$(@D)"
	$(COMPILE) $(LDFLAGS) -o "$@" src/launcher.c $(WIRE_SOURCES) $(LDLIBS)

$(PLUGIN): $(PLUGIN_SOURCES) src/editor.h $(WIRE_HEADERS) | check-lua
	@mkdir -p "$(@D)"
	$(COMPILE) -fPIC -shared $(LUA_CFLAGS) $(LDFLAGS) -o "$@" $(PLUGIN_SOURCES) $(LUA_LIBS) $(LDLIBS)

test: all $(BUILD)/test-suite
	"$(BUILD)/test-suite" "$(VIM_BIN)"

$(BUILD)/test-suite: $(BUILD)/tests/test.o
	$(CC) $(LDFLAGS) -o "$@" "$<" -lutil $(LDLIBS)
