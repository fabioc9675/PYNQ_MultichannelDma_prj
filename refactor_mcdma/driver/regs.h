/*
 * regs.h - Access to a window of 32-bit registers.
 * The driver only needs a pointer to the first register: how that pointer
 * was obtained (UIO, /dev/mem, bare-metal address, PC model) is the
 * platform's business.
 */
#ifndef REGS_H
#define REGS_H

#include <stdint.h>

typedef volatile uint32_t *regs_t;

static inline uint32_t reg_read(regs_t r, uint32_t off) { return r[off / 4]; }
static inline void reg_write(regs_t r, uint32_t off, uint32_t v) { r[off / 4] = v; }

#endif
