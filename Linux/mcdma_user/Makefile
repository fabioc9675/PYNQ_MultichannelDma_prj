# Build on the board (PYNQ Linux, gcc): make        Run: sudo ./ramp_test
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I/usr/include/xrt
LDLIBS += -lxrt_coreutil

ramp_test: ramp_test.c mcdma_user.c pynq_mem.c mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ ramp_test.c mcdma_user.c pynq_mem.c $(LDLIBS)

clean:
	rm -f ramp_test

.PHONY: clean