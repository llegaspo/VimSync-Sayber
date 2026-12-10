CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -Isrc
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic
COMPILE = $(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS)
BUILD ?= build

# Build against each editor's Lua version.
NVIM_LUA_PKG ?= luajit

# Detect the Lua version built into Vim.
ifndef VIM_LUA_PKG
VIMS_LUA := $(shell vim -Nu NONE -i NONE -es '+lua io.write(_VERSION:sub(5))' '+qa!' </dev/null 2>/dev/null)
ifeq ($(VIMS_LUA),5.1)
VIM_LUA_PKG = luajit
else ifneq ($(VIMS_LUA),)
VIM_LUA_PKG = lua$(VIMS_LUA)
else
# Default to Lua 5.4 if Vim has no Lua.
VIM_LUA_PKG = lua5.4
endif
endif

# Put the Lua version in the plugin path.
VIM_LUA_VERSION = $(if $(findstring luajit,$(VIM_LUA_PKG)),5.1,$(shell $(PKG_CONFIG) --modversion $(VIM_LUA_PKG) 2>/dev/null | cut -d. -f1,2))
HAVE_VIM_LUA := $(shell $(PKG_CONFIG) --exists $(VIM_LUA_PKG) 2>/dev/null && echo yes)

NVIM_LUA_CFLAGS = $$($(PKG_CONFIG) --cflags $(NVIM_LUA_PKG))
NVIM_LUA_LIBS = $$($(PKG_CONFIG) --libs $(NVIM_LUA_PKG))
VIM_LUA_CFLAGS = -DVIMSYNC_CLASSIC $$($(PKG_CONFIG) --cflags $(VIM_LUA_PKG))
VIM_LUA_LIBS = $$($(PKG_CONFIG) --libs $(VIM_LUA_PKG))

# Source files
SHARED_SRC = src/protocol.c src/network.c
SERVER_SRC = src/server.c src/document.c $(SHARED_SRC)
PLUGIN_SRC = src/plugin.c src/editor.c $(SHARED_SRC)
HEADERS = src/protocol.h src/network.h src/document.h src/server.h src/editor.h

# Build targets
NVIM_PLUGIN = $(BUILD)/nvim/5.1/vimsync.so
VIM_PLUGIN = $(BUILD)/vim/$(VIM_LUA_VERSION)/vimsync.so

# Wrap socket calls for tests without loopback.
TEST_WRAP = -Wl,--wrap=connect_to_server,--wrap=finish_connecting

.PHONY: all server client nvim vim test test-tcp test-vim clean

all: server nvim $(if $(HAVE_VIM_LUA),vim)
server: $(BUILD)/vimsync-server
client: $(BUILD)/vimsync
nvim: client $(NVIM_PLUGIN)
vim: client $(VIM_PLUGIN)

$(BUILD)/vimsync-server: src/server_main.c $(SERVER_SRC) $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) -o $@ src/server_main.c $(SERVER_SRC) $(LDLIBS)

$(BUILD)/vimsync: src/launcher.c $(SHARED_SRC) $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) -o $@ src/launcher.c $(SHARED_SRC) $(LDLIBS)

$(NVIM_PLUGIN): $(PLUGIN_SRC) $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) -fPIC -shared $(NVIM_LUA_CFLAGS) $(LDFLAGS) -o $@ $(PLUGIN_SRC) $(NVIM_LUA_LIBS) $(LDLIBS)

$(VIM_PLUGIN): $(PLUGIN_SRC) $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) -fPIC -shared $(VIM_LUA_CFLAGS) $(LDFLAGS) -o $@ $(PLUGIN_SRC) $(VIM_LUA_LIBS) $(LDLIBS)

# Test targets
$(BUILD)/test-suite: tests/test.c $(SERVER_SRC) $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) $(LDFLAGS) -o $@ tests/test.c $(SERVER_SRC) -lutil $(LDLIBS)

$(BUILD)/test-nvim.so: $(PLUGIN_SRC) tests/connected.c $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) -fPIC -shared $(NVIM_LUA_CFLAGS) $(LDFLAGS) $(TEST_WRAP) -o $@ $(PLUGIN_SRC) tests/connected.c $(NVIM_LUA_LIBS) $(LDLIBS)

$(BUILD)/test-vim-$(VIM_LUA_VERSION).so: $(PLUGIN_SRC) tests/connected.c $(HEADERS)
	@mkdir -p $(@D)
	$(COMPILE) -fPIC -shared $(VIM_LUA_CFLAGS) $(LDFLAGS) $(TEST_WRAP) -o $@ $(PLUGIN_SRC) tests/connected.c $(VIM_LUA_LIBS) $(LDLIBS)

test test-tcp: server nvim $(BUILD)/test-suite $(BUILD)/test-nvim.so
	$(BUILD)/test-suite $(BUILD)/vimsync-server $(NVIM_PLUGIN) $(BUILD)/test-nvim.so nvim $(if $(filter test-tcp,$@),tcp,auto)

test-vim: server vim $(BUILD)/test-suite $(BUILD)/test-vim-$(VIM_LUA_VERSION).so
	@command -v vim >/dev/null || { echo "test-vim requires classic Vim with +lua and +timers" >&2; exit 1; }
	$(BUILD)/test-suite $(BUILD)/vimsync-server $(VIM_PLUGIN) $(BUILD)/test-vim-$(VIM_LUA_VERSION).so vim auto

clean:
	$(RM) -r $(BUILD)
