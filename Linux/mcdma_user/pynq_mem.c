/*
 * pynq_mem.c - Platform layer for the Linux of PYNQ: registers through
 * /dev/mem, DMA memory from the CMA through XRT (zocl), as PYNQ allocate()
 * does. A "normal" (not cacheable) XRT buffer is mapped write-combine, that
 * is, without CPU cache: no flush/invalidate is needed. Needs root (sudo).
 */
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xrt/xrt_device.h>
#include <xrt/xrt_bo.h>
#include "mcdma_user.h"

int mmio_open(mmio_t *m, uint32_t phys, size_t size)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC); /* O_SYNC: uncached mapping */
    void *p;

    if (fd < 0)
    {
        perror("open /dev/mem");
        return -1;
    }
    p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys);
    close(fd); /* the mapping stays valid */
    if (p == MAP_FAILED)
    {
        perror("mmap /dev/mem");
        return -1;
    }
    m->regs = p;
    m->phys = phys;
    m->size = size;
    return 0;
}

void mmio_close(mmio_t *m)
{
    munmap((void *)m->regs, m->size);
}

int dmamem_open(dmamem_t *d, size_t size)
{
    uint64_t phys;

    d->dev = xrtDeviceOpen(0); /* /dev/dri/renderD128 (zocl) */
    if (d->dev == NULL)
    {
        fprintf(stderr, "xrtDeviceOpen(0) failed\n");
        return -1;
    }
    /* flags 0 = normal (not cacheable): CMA, mapped without cache.
       Memory bank 0: if the loaded xclbin has no such bank, zocl uses CMA anyway. */
    d->bo = xrtBOAlloc(d->dev, size, 0, 0);
    if (d->bo == NULL)
    {
        fprintf(stderr, "xrtBOAlloc(%zu bytes) failed\n", size);
        xrtDeviceClose(d->dev);
        return -1;
    }
    d->virt = xrtBOMap(d->bo);
    phys = xrtBOAddress(d->bo);
    if (d->virt == NULL || phys > 0xFFFFFFFFu)
    {
        fprintf(stderr, "xrtBOMap/xrtBOAddress failed\n");
        dmamem_close(d);
        return -1;
    }
    d->phys = (uint32_t)phys;
    d->size = size;
    d->used = 0;
    return 0;
}

void dmamem_close(dmamem_t *d)
{
    xrtBOFree(d->bo); /* also unmaps it */
    xrtDeviceClose(d->dev);
}