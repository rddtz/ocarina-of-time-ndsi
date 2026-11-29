CC ?= cc
CFLAGS := -std=c11 -Wall -Wextra -Werror -I../../probe/source

all: run

test_frame_stats: test_frame_stats.c ../../probe/source/frame_stats.c
	$(CC) $(CFLAGS) -o $@ $^

run: test_frame_stats
	./test_frame_stats

clean:
	rm -f test_frame_stats

.PHONY: all run clean
