VIM_BIN ?= vim
CFLAGS ?= -O2 -g
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic
BUILD = build

.PHONY: all check-lua test
all: check-lua $(BUILD)

# Run a Lua command so this also catches a missing dynamic Lua library.
check-lua:
	@lua=$$("$(VIM_BIN)" -Nu NONE -i NONE -es '+lua io.write("ok")' '+qa!' </dev/null 2>/dev/null); \
	if [ "$$lua" != ok ]; then \
		printf '%s\n' 'VimSync requires Vim with Lua support (+lua). Check with vim --version.' >&2; \
		exit 1; \
	fi

$(BUILD):
	mkdir -p "$@"

$(BUILD)/%.o: %.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -c "$<" -o "$@"

test: all $(BUILD)/test-suite
	"$(BUILD)/test-suite" "$(VIM_BIN)"

$(BUILD)/test-suite: $(BUILD)/tests/test.o
	$(CC) $(LDFLAGS) -o "$@" "$<" -lutil $(LDLIBS)
