# SPDX-License-Identifier: GPL-2.0
CC     = clang
CFLAGS = -Wall -Wextra -O1 -I../../common
COMMON = ../../common/lan7500_proto.c ../../common/lan7500_init.c ../../common/lan7500_mii.c

all: lan7500-probe

lan7500-probe: probe.c usb_backend.c $(COMMON)
	$(CC) $(CFLAGS) -o $@ $^ -framework IOKit -framework CoreFoundation

test: tests/test_proto.c ../../common/lan7500_proto.c
	$(CC) $(CFLAGS) -o test_proto $^ && ./test_proto

clean:
	rm -f lan7500-probe test_proto

.PHONY: all test clean
