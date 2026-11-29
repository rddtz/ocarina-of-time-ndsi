# Host tests for the renderer. Run from anywhere: make -C tests/host/renderer
ROOT   := ../../..
CC     ?= cc
CFLAGS := -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-braces \
          -D_LANGUAGE_C -DF3DEX_GBI_2 \
          -include host_ultratypes.h -I$(ROOT)/game/include -I$(ROOT)/renderer/include -I$(ROOT)/renderer/src -I.
BUILD  := build

TESTS  := test_gbi test_mtx test_decode test_matrix_state test_light test_tex_decode
SRC    := $(ROOT)/renderer/src

all: run

$(BUILD):
	mkdir -p $@

$(BUILD)/test_gbi: test_gbi.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

$(BUILD)/test_mtx: test_mtx.c $(SRC)/mtx_convert.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

DEC    := $(SRC)/rsp_decode.c $(SRC)/mtx_convert.c $(SRC)/rsp_light.c $(SRC)/rdp_tex.c $(SRC)/tex_decode.c $(SRC)/rsp_cc.c $(SRC)/tex_cache.c $(SRC)/tex_pack.c rec_backend.c

$(BUILD)/test_decode: test_decode.c $(DEC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

$(BUILD)/test_matrix_state: test_matrix_state.c $(DEC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

$(BUILD)/test_light: test_light.c $(DEC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_tex_decode: test_tex_decode.c $(SRC)/tex_decode.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

run: $(addprefix $(BUILD)/,$(TESTS))
	@for t in $^; do ./$$t || exit 1; done

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
