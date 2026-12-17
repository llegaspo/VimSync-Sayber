VIM_BIN ?= vim
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic
COMPILE = $(CC) $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L -Isrc $(CFLAGS) $(WARNINGS)
BUILD = build

# Use Vim's Lua version for the module path and detect LuaJIT's package name.
VIM_LUA_INFO := $(shell "$(VIM_BIN)" -Nu NONE -i NONE -es \
	'+lua local version = _VERSION:sub(5); io.write(version, " ", jit and "luajit" or "lua" .. version)' \
	'+qa!' </dev/null 2>/dev/null)
VIM_LUA_VERSION = $(word 1,$(VIM_LUA_INFO))
VIM_LUA_PKG = $(word 2,$(VIM_LUA_INFO))
LUA_CFLAGS = $$($(PKG_CONFIG) --cflags "$(VIM_LUA_PKG)")
LUA_LIBS = $$($(PKG_CONFIG) --libs "$(VIM_LUA_PKG)")

WIRE_SOURCES = src/network.c src/protocol.c
WIRE_HEADERS = src/network.h src/protocol.h
WIRE_OBJECTS = $(WIRE_SOURCES:%.c=$(BUILD)/%.o)
SERVER_SOURCES = src/server_main.c src/server.c src/document.c $(WIRE_SOURCES)
SERVER_HEADERS = src/server.h src/document.h $(WIRE_HEADERS)
PLUGIN_SOURCES = src/plugin.c src/editor.c src/edit.c $(WIRE_SOURCES)
PLUGIN = $(BUILD)/vim/$(VIM_LUA_VERSION)/vimsync.so

.PHONY: all check-lua test
all: check-lua $(BUILD)/vimsync $(BUILD)/vimsync-server $(PLUGIN) $(BUILD)/src/document.o

# An empty result also catches a missing dynamic Lua library.
check-lua:
	@if [ -z "$(VIM_LUA_INFO)" ]; then \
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

$(BUILD)/src/document.o $(BUILD)/tests/test.o: src/document.h $(WIRE_HEADERS)
$(BUILD)/src/edit.o $(BUILD)/tests/test.o: src/edit.h src/protocol.h

$(BUILD)/vimsync: src/launcher.c $(WIRE_SOURCES) $(WIRE_HEADERS)
	@mkdir -p "$(@D)"
	$(COMPILE) $(LDFLAGS) -o "$@" src/launcher.c $(WIRE_SOURCES) $(LDLIBS)

$(BUILD)/vimsync-server: $(SERVER_SOURCES) $(SERVER_HEADERS)
	@mkdir -p "$(@D)"
	$(COMPILE) $(LDFLAGS) -o "$@" $(SERVER_SOURCES) $(LDLIBS)

$(PLUGIN): $(PLUGIN_SOURCES) src/editor.h src/edit.h $(WIRE_HEADERS) | check-lua
	@mkdir -p "$(@D)"
	$(COMPILE) -fPIC -shared $(LUA_CFLAGS) $(LDFLAGS) -o "$@" $(PLUGIN_SOURCES) $(LUA_LIBS) $(LDLIBS)

test: all $(BUILD)/test-suite
	"$(BUILD)/test-suite" "$$(command -v "$(VIM_BIN)")" "$(BUILD)/vimsync-server" "$(BUILD)/vimsync"

$(WIRE_OBJECTS): $(WIRE_HEADERS)

$(BUILD)/test-suite: $(BUILD)/tests/test.o $(BUILD)/src/edit.o $(BUILD)/src/document.o $(WIRE_OBJECTS)
	$(CC) $(LDFLAGS) -o "$@" $^ -lutil $(LDLIBS)
