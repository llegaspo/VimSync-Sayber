CFLAGS ?= -O2 -g
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic
BUILD = build

.PHONY: all
all: $(BUILD)

$(BUILD):
	mkdir -p "$@"

$(BUILD)/%.o: %.c
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -c "$<" -o "$@"
