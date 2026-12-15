/*
 * common.h - Small helpers shared by the applications: clocks and giving a
 * channel its DMA memory (the glue between platform and driver).
 */
#ifndef COMMON_H
#define COMMON_H

#include <stdint.h>
#include <time.h>
#include "dmamem.h"
#include "mcdma.h"

static inline double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static inline double cpu_us(void) /* CPU time of this process (user + kernel) */
{
    struct timespec t;

    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* Bytes of DMA memory for one channel of n descriptors (plus alignment) */
static inline size_t chan_mem_bytes(int n, uint32_t buf_bytes)
{
    return S2MM_BD_BYTES(n) + (size_t)n * buf_bytes + 2 * MCDMA_BD_ALIGN;
}

/* Cut the descriptors and the buffers of channel ch from mem and build its ring */
static inline int chan_setup(s2mm_chan_t *c, dmamem_t *mem, regs_t mcdma, int ch, int n, uint32_t buf_bytes)
{
    uint64_t bd_phys, buf_phys;
    volatile void *bd = dmamem_alloc(mem, S2MM_BD_BYTES(n), MCDMA_BD_ALIGN, &bd_phys);
    volatile void *buf = dmamem_alloc(mem, (size_t)n * buf_bytes, MCDMA_BD_ALIGN, &buf_phys);

    if (bd == NULL || buf == NULL)
        return -1;
    s2mm_chan_init(c, mcdma, ch, bd, bd_phys, buf, buf_phys, n, buf_bytes);
    return 0;
}

#endif
