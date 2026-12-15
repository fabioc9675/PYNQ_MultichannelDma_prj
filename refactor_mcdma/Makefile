# On the KR260 (PetaLinux with gcc and XRT):   make          -> ramp_test, stream8
# On a Linux PC, against the model (no board):  make sim      -> sim_ramp_test, sim_stream8
#
#   app/       ramp_test.c, stream8.c        what is tested     (uses driver + platform)
#   driver/    mcdma.c, ramps.c              the hardware       (registers, descriptors: no Linux)
#   platform/  uio.c, dmamem_xrt.c           Linux: UIO + XRT   (sim/ replaces it on the PC)
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -Iapp -Idriver -Iplatform
DRIVER = driver/mcdma.c driver/ramps.c
PLATFORM = platform/uio.c platform/dmamem_xrt.c
SIM = sim/sim_platform.c
HEADERS = $(wildcard app/*.h driver/*.h platform/*.h)

all: ramp_test stream8

ramp_test stream8: %: app/%.c $(DRIVER) $(PLATFORM) $(HEADERS)
	$(CC) $(CPPFLAGS) -I/usr/include/xrt $(CFLAGS) -o $@ app/$@.c $(DRIVER) $(PLATFORM) -lxrt_coreutil

sim: sim_ramp_test sim_stream8

sim_ramp_test sim_stream8: sim_%: app/%.c $(DRIVER) $(SIM) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ app/$*.c $(DRIVER) $(SIM) -pthread

clean:
	rm -f ramp_test stream8 sim_ramp_test sim_stream8

.PHONY: all sim clean
