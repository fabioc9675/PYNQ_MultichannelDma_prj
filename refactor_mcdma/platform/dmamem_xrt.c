/*
 * dmamem_xrt.c - DMA memory from XRT (zocl). See dmamem.h.
 * Needs the zocl node in the overlay (/dev/dri/renderD128); no xclbin.
 */
#include <stdio.h>
#include <xrt/xrt_bo.h>
#include <xrt/xrt_device.h>
#include "dmamem.h"

int dmamem_open(dmamem_t *d, size_t size)
{
    xrtDeviceHandle dev = xrtDeviceOpen(0);
    xrtBufferHandle bo;

    if (dev == NULL)
    {
        fprintf(stderr, "xrtDeviceOpen(0) failed: is the zocl node in the overlay (ls /dev/dri)?\n");
        return -1;
    }
    bo = xrtBOAlloc(dev, size, 0, 0); /* flags 0 = normal: CMA, mapped without CPU cache */
    if (bo == NULL)
    {
        fprintf(stderr, "xrtBOAlloc(%zu bytes) failed\n", size);
        xrtDeviceClose(dev);
        return -1;
    }
    d->priv[0] = dev;
    d->priv[1] = bo;
    d->virt = xrtBOMap(bo);
    d->phys = xrtBOAddress(bo);
    if (d->virt == NULL)
    {
        fprintf(stderr, "xrtBOMap failed\n");
        dmamem_close(d);
        return -1;
    }
    d->size = size;
    d->used = 0;
    printf("DMA memory (CMA through XRT): phys 0x%010llX, %zu bytes, uncached\n",
           (unsigned long long)d->phys, d->size);
    return 0;
}

void dmamem_close(dmamem_t *d)
{
    xrtBOFree(d->priv[1]); /* also unmaps it */
    xrtDeviceClose(d->priv[0]);
}

volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint64_t *phys)
{
    size_t off = (d->used + align - 1) & ~(align - 1);

    if (off + bytes > d->size)
    {
        fprintf(stderr, "dmamem_alloc: %zu bytes do not fit (%zu of %zu used)\n", bytes, d->used, d->size);
        return NULL;
    }
    d->used = off + bytes;
    *phys = d->phys + off;
    return d->virt + off;
}
