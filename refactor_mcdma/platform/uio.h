/*
 * uio.h - Registers and interrupts from Linux user space through UIO.
 *
 * Devices are found by NAME (the node name in the overlay), because the
 * numbers /dev/uioN depend on the probe order.
 *   - A node with a `reg` (mcdma, ramp_gpio, ovf_gpio): its registers are
 *     map0, mapped with mmap().
 *   - A node with only `interrupts` (s2mm_ch1..8): one interrupt. read()
 *     blocks until it comes; the kernel then disables it (it is level
 *     triggered) until 1 is written to the device.
 */
#ifndef UIO_H
#define UIO_H

#include <stddef.h>

volatile void *uio_map(const char *name, size_t *size); /* registers (map0), or NULL */
int uio_open(const char *name);                         /* fd of the device, or -1 */
void uio_close(int fd);
void uio_irq_enable(int fd); /* write 1: interrupt on again */

/* Sleep until at least one of the n devices interrupts (fds < 0 are skipped)
   or timeout_ms passes. Reads the interrupt of every ready device and sets
   ready[i] = 1 for it. Returns how many are ready, 0 on timeout, -1 on error. */
int uio_irq_wait_any(const int *fds, int n, int timeout_ms, int *ready);

#endif
