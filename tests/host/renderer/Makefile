# Host tests for the renderer. Run from anywhere: make -C tests/host/renderer
ROOT   := ../../..
CC     ?= cc
CFLAGS := -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-braces \
          -D_LANGUAGE_C -DF3DEX_GBI_2 \
          -include host_ultratypes.h -I$(ROOT)/game/include -I$(ROOT)/renderer/include -I$(ROOT)/renderer/src -I.
BUILD  := build

TESTS  := test_gbi

all: run

$(BUILD):
	mkdir -p $@

$(BUILD)/test_gbi: test_gbi.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

run: $(addprefix $(BUILD)/,$(TESTS))
	@for t in $^; do ./$$t || exit 1; done

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
