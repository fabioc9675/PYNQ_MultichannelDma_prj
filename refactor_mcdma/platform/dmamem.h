/*
 * dmamem.h - Memory the DMA can use: physically contiguous, with its virtual
 * address (for the CPU) and its physical address (for the DMA).
 *
 * One implementation per way of getting it:
 *   dmamem_xrt.c   buffer object of XRT (driver zocl, from the CMA), mapped
 *                  WITHOUT CPU cache: no flush/invalidate needed.
 *   (others possible: u-dma-buf, reserved-memory + /dev/mem, bare-metal.)
 * Open one big piece, then cut it with dmamem_alloc().
 */
#ifndef DMAMEM_H
#define DMAMEM_H

#include <stddef.h>
#include <stdint.h>

typedef struct
{
    void *priv[2];          /* implementation data (XRT: device, buffer object) */
    volatile uint8_t *virt; /* virtual address of the whole piece */
    uint64_t phys;          /* physical address of the whole piece */
    size_t size;
    size_t used;
} dmamem_t;

int dmamem_open(dmamem_t *d, size_t size); /* 0 = ok */
void dmamem_close(dmamem_t *d);
/* `bytes` aligned to `align` (power of 2): virtual address, physical in *phys; NULL if it does not fit */
volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint64_t *phys);

#endif
