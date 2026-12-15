# Build on the board (PYNQ Linux, gcc): make        Run: sudo ./ramp_test, sudo ./stream_test
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I/usr/include/xrt
LDLIBS += -lxrt_coreutil
LIB = mcdma_user.c pynq_mem.c

all: ramp_test stream_test irq_test

ramp_test: ramp_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ ramp_test.c $(LIB) $(LDLIBS)

stream_test: stream_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ stream_test.c $(LIB) $(LDLIBS)

irq_test: irq_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ irq_test.c $(LIB) $(LDLIBS)

clean:
	rm -f ramp_test stream_test irq_test

.PHONY: all clean