CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -Wshadow -O2 -g
CPPFLAGS += -Isrc -D_POSIX_C_SOURCE=200809L
BUILD := build

LIB_SRC := $(shell find src -name '*.c' ! -name main.c | sort)
LIB_OBJ := $(LIB_SRC:%.c=$(BUILD)/%.o)
MAIN_OBJ := $(BUILD)/src/main.o
TEST_SRC := $(sort $(wildcard tests/test_*.c))
TEST_OBJ := $(TEST_SRC:%.c=$(BUILD)/%.o)
TEST_BIN := $(TEST_SRC:tests/%.c=$(BUILD)/tests/%)

.PHONY: all test test-asan e2e clean
.SECONDARY:

ifneq ($(wildcard src/main.c),)
all: $(BUILD)/parendb
else
all: $(LIB_OBJ)
endif

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/parendb: $(MAIN_OBJ) $(LIB_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ -lm

$(TEST_BIN): $(BUILD)/tests/%: $(BUILD)/tests/%.o $(LIB_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ -lm

test: $(TEST_BIN)
	@for t in $(TEST_BIN); do echo "== $$t"; ./$$t || exit 1; done

e2e: $(BUILD)/parendb
	BIN=$(BUILD)/parendb sh tests/e2e/run.sh

test-asan:
	$(MAKE) clean
	$(MAKE) test CFLAGS="-std=c11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer"
	$(MAKE) clean

clean:
	rm -rf $(BUILD)

-include $(LIB_OBJ:.o=.d) $(TEST_OBJ:.o=.d) $(MAIN_OBJ:.o=.d)
