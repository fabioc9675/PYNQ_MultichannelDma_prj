/*
 * mcdma8.c - Platform (UIO, XRT memory) and MCDMA layer. See mcdma8.h.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xrt/xrt_bo.h>
#include <xrt/xrt_device.h>
#include "mcdma8.h"

/* ---------------- Platform ---------------- */

/* Read a one-line sysfs file into buf (without the newline); 0 = ok */
static int read_line(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");

    if (f == NULL)
        return -1;
    if (fgets(buf, (int)len, f) == NULL)
        buf[0] = '\0';
    fclose(f);
    buf[strcspn(buf, "\n")] = '\0';
    return 0;
}

/* UIO devices are numbered in probe order: find them by name (the node name) */
int uio_find(const char *name)
{
    char path[64], line[64];

    for (int n = 0; n < 32; n++)
    {
        snprintf(path, sizeof path, "/sys/class/uio/uio%d/name", n);
        if (read_line(path, line, sizeof line) == 0 && strcmp(line, name) == 0)
            return n;
    }
    fprintf(stderr, "no UIO device named %s (overlay loaded? sudo sh uio_bind.sh?)\n", name);
    return -1;
}

int uio_open(const char *name)
{
    char path[32];
    int n = uio_find(name), fd;

    if (n < 0)
        return -1;
    snprintf(path, sizeof path, "/dev/uio%d", n);
    fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0)
        perror(path);
    return fd;
}

/* The registers of a UIO device with a `reg`: its map0, offset 0 of mmap() */
regs_t uio_map(const char *name, size_t *size)
{
    char path[64], line[64];
    int n = uio_find(name), fd;
    void *p;

    if (n < 0)
        return NULL;
    snprintf(path, sizeof path, "/sys/class/uio/uio%d/maps/map0/size", n);
    if (read_line(path, line, sizeof line))
    {
        fprintf(stderr, "%s has no map0: does its node have a reg?\n", name);
        return NULL;
    }
    *size = strtoul(line, NULL, 0);
    snprintf(path, sizeof path, "/dev/uio%d", n);
    fd = open(path, O_RDWR | O_SYNC);
    if (fd < 0)
    {
        perror(path);
        return NULL;
    }
    p = mmap(NULL, *size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); /* 0 = map0 */
    close(fd);
    if (p == MAP_FAILED)
    {
        perror("mmap uio");
        return NULL;
    }
    printf("%s: /dev/uio%d, %zu bytes of registers\n", name, n, *size);
    return p;
}

void uio_irq_enable(int fd)
{
    uint32_t one = 1;

    if (write(fd, &one, sizeof one) != sizeof one)
        perror("write uio");
}

int uio_irq_wait(int fd)
{
    uint32_t count;

    return read(fd, &count, sizeof count) == sizeof count ? 0 : -1;
}

int dmamem_open(dmamem_t *d, size_t size)
{
    d->dev = xrtDeviceOpen(0); /* /dev/dri/renderD128 (zocl) */
    if (d->dev == NULL)
    {
        fprintf(stderr, "xrtDeviceOpen(0) failed: is the zocl node in the overlay (ls /dev/dri)?\n");
        return -1;
    }
    /* flags 0 = normal (not cacheable): CMA, mapped without CPU cache */
    d->bo = xrtBOAlloc(d->dev, size, 0, 0);
    if (d->bo == NULL)
    {
        fprintf(stderr, "xrtBOAlloc(%zu bytes) failed\n", size);
        xrtDeviceClose(d->dev);
        return -1;
    }
    d->virt = xrtBOMap(d->bo);
    d->phys = xrtBOAddress(d->bo);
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
    xrtBOFree(d->bo); /* also unmaps it */
    xrtDeviceClose(d->dev);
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

/* ---------------- MCDMA ---------------- */

static inline uint32_t lo32(uint64_t a) { return (uint32_t)a; }
static inline uint32_t hi32(uint64_t a) { return (uint32_t)(a >> 32); }

int mcdma_s2mm_reset(regs_t mc)
{
    reg_write(mc, S2MM_REG(MCDMA_CCR), MCDMA_CCR_RESET);
    for (int i = 0; i < 100000; i++)
        if (!(reg_read(mc, S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RESET))
            return 0;
    return -1;
}

uint64_t s2mm_bd_phys(const s2mm_ring_t *r, int i)
{
    return r->bd_phys + (uint64_t)i * sizeof(mcdma_bd_t);
}

int s2mm_ring_init(s2mm_ring_t *r, dmamem_t *d, int n, uint32_t buf_bytes)
{
    r->n = n;
    r->buf_bytes = buf_bytes;
    r->bd = dmamem_alloc(d, (size_t)n * sizeof(mcdma_bd_t), 64, &r->bd_phys);
    r->buf = dmamem_alloc(d, (size_t)n * buf_bytes, 64, &r->buf_phys);
    if (r->bd == NULL || r->buf == NULL)
        return -1;

    /* Word by word: uncached memory, no memset/memcpy */
    for (int i = 0; i < n; i++)
    {
        volatile uint32_t *w = (volatile uint32_t *)&r->bd[i];
        uint64_t next = s2mm_bd_phys(r, (i + 1) % n);
        uint64_t buf = r->buf_phys + (uint64_t)i * buf_bytes;

        for (unsigned k = 0; k < sizeof(mcdma_bd_t) / 4; k++)
            w[k] = 0;
        r->bd[i].nxtdesc = lo32(next);
        r->bd[i].nxtdesc_msb = hi32(next);
        r->bd[i].buffer_address = lo32(buf);
        r->bd[i].buffer_address_msb = hi32(buf);
        r->bd[i].control = buf_bytes;
    }
    for (size_t k = 0; k < (size_t)n * buf_bytes / 4; k++)
        r->buf[k] = 0xDEADBEEF;
    return 0;
}

void s2mm_set_irq(regs_t mc, int ch, int coalesce)
{
    uint32_t cr = reg_read(mc, S2MM_CH_REG(ch, MCDMA_CR));

    cr &= ~(MCDMA_CR_COALESCE_MASK | MCDMA_CR_IOC_IRQ | MCDMA_CR_DLY_IRQ | MCDMA_CR_ERR_IRQ);
    if (coalesce > 0)
        cr |= ((uint32_t)coalesce << MCDMA_CR_COALESCE_SHIFT) | MCDMA_CR_IOC_IRQ | MCDMA_CR_ERR_IRQ;
    else
        cr |= 1u << MCDMA_CR_COALESCE_SHIFT;
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_CR), cr);
}

/* Same order as XMcDma_ChanToHw: CURDESC, RS, channel fetch, TAILDESC, CHEN.
   TAILDESC = descriptor `last`: the channel stops after it. 64-bit pointers:
   low word then high word, as the Vitis driver does. */
void s2mm_start(regs_t mc, int ch, const s2mm_ring_t *r, int last)
{
    uint64_t cur = s2mm_bd_phys(r, 0), tail = s2mm_bd_phys(r, last);

    __sync_synchronize(); /* descriptors in memory before the DMA reads them */
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_CURDESC), lo32(cur));
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_CURDESC_MSB), hi32(cur));
    reg_write(mc, S2MM_REG(MCDMA_CCR), reg_read(mc, S2MM_REG(MCDMA_CCR)) | MCDMA_CCR_RS);
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_CR), reg_read(mc, S2MM_CH_REG(ch, MCDMA_CR)) | MCDMA_CR_FETCH);
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), lo32(tail));
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC_MSB), hi32(tail));
    reg_write(mc, S2MM_REG(MCDMA_CHEN), reg_read(mc, S2MM_REG(MCDMA_CHEN)) | (1u << (ch - 1)));
}

/* Give descriptor i back to the running channel: clear its status (the DMA
   refuses a BD that is already Cmplt) and move TAILDESC to it. */
void s2mm_rearm(regs_t mc, int ch, const s2mm_ring_t *r, int i)
{
    uint64_t tail = s2mm_bd_phys(r, i);

    r->bd[i].status = 0;
    r->bd[i].sideband = 0;
    __sync_synchronize(); /* the cleared status before the new tail */
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), lo32(tail));
    reg_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC_MSB), hi32(tail));
}

/* Does not read PKTDROP per channel: it clears on read */
void mcdma_s2mm_print_regs(regs_t mc, int nch)
{
    uint32_t csr = reg_read(mc, S2MM_REG(MCDMA_CSR));

    printf("S2MM: CCR 0x%08X  CSR 0x%08X%s%s  CHEN 0x%08X  ERR 0x%08X  dropped (total) %u\n",
           reg_read(mc, S2MM_REG(MCDMA_CCR)), csr,
           (csr & MCDMA_CSR_HALTED) ? " Halted" : "", (csr & MCDMA_CSR_IDLE) ? " Idle" : "",
           reg_read(mc, S2MM_REG(MCDMA_CHEN)), reg_read(mc, S2MM_REG(MCDMA_ERR)),
           reg_read(mc, S2MM_REG(MCDMA_CPKTDROP)));
    for (int ch = 1; ch <= nch; ch++)
        printf("ch%d: CR 0x%08X  SR 0x%08X\n", ch,
               reg_read(mc, S2MM_CH_REG(ch, MCDMA_CR)), reg_read(mc, S2MM_CH_REG(ch, MCDMA_SR)));
}
