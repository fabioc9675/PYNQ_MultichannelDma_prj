# Build on the KR260 (PetaLinux with gcc and XRT): make        Run: sudo ./ramp_test, sudo ./stream8
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I/usr/include/xrt
LDLIBS += -lxrt_coreutil
LIB = mcdma8.c

all: ramp_test stream8

ramp_test: ramp_test.c $(LIB) mcdma8.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ ramp_test.c $(LIB) $(LDLIBS)

stream8: stream8.c $(LIB) mcdma8.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ stream8.c $(LIB) $(LDLIBS)

clean:
	rm -f ramp_test stream8

.PHONY: all clean
