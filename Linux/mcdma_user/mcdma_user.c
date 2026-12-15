/*
 * mcdma_user.c - MCDMA layer: works on whatever the platform layer gives
 * (register window + DMA memory with virtual and physical addresses).
 */
#include <stdio.h>
#include "mcdma_user.h"

volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint32_t *phys)
{
    size_t off = (d->used + align - 1) & ~(align - 1);

    if (off + bytes > d->size)
    {
        fprintf(stderr, "dmamem_alloc: %zu bytes do not fit (%zu of %zu used)\n",
                bytes, d->used, d->size);
        return NULL;
    }
    d->used = off + bytes;
    *phys = d->phys + (uint32_t)off;
    return d->virt + off;
}

int mcdma_s2mm_reset(const mmio_t *mc)
{
    mmio_write(mc, S2MM_REG(MCDMA_CCR), MCDMA_CCR_RESET);
    for (int i = 0; i < 100000; i++)
    {
        if (!(mmio_read(mc, S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RESET))
            return 0;
    }
    return -1;
}

uint32_t s2mm_bd_phys(const s2mm_chain_t *c, int i)
{
    return c->bd_phys + (uint32_t)i * sizeof(mcdma_bd_t);
}

int s2mm_chain_init(s2mm_chain_t *c, dmamem_t *d, int n, uint32_t buf_bytes)
{
    c->n = n;
    c->buf_bytes = buf_bytes;
    c->bd = dmamem_alloc(d, (size_t)n * sizeof(mcdma_bd_t), 64, &c->bd_phys);
    c->buf = dmamem_alloc(d, (size_t)n * buf_bytes, 64, &c->buf_phys);
    if (c->bd == NULL || c->buf == NULL)
        return -1;

    /* Word by word: the memory is uncached, so no memset/memcpy
       (they may use accesses that uncached memory does not accept) */
    for (int i = 0; i < n; i++)
    {
        volatile uint32_t *w = (volatile uint32_t *)&c->bd[i];
        for (unsigned k = 0; k < sizeof(mcdma_bd_t) / 4; k++)
            w[k] = 0;
        c->bd[i].nxtdesc = s2mm_bd_phys(c, (i + 1) % n);
        c->bd[i].buffer_address = c->buf_phys + (uint32_t)i * buf_bytes;
        c->bd[i].control = buf_bytes;
    }
    for (size_t k = 0; k < (size_t)n * buf_bytes / 4; k++)
        c->buf[k] = 0xDEADBEEF;
    return 0;
}

/* Same order as XMcDma_ChanToHw and the PYNQ notebook. TAILDESC = last BD:
   the channel stops there. */
void mcdma_s2mm_start(const mmio_t *mc, int ch, const s2mm_chain_t *c)
{
    __sync_synchronize(); /* descriptors in memory before the DMA reads them */
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_CURDESC), s2mm_bd_phys(c, 0));
    mmio_write(mc, S2MM_REG(MCDMA_CCR), mmio_read(mc, S2MM_REG(MCDMA_CCR)) | MCDMA_CCR_RS);
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_CR),
               mmio_read(mc, S2MM_CH_REG(ch, MCDMA_CR)) | MCDMA_CR_FETCH);
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), s2mm_bd_phys(c, c->n - 1));
    mmio_write(mc, S2MM_REG(MCDMA_CHEN),
               mmio_read(mc, S2MM_REG(MCDMA_CHEN)) | (1u << (ch - 1)));
}

/* Give descriptor i back to the DMA while the channel runs: clear its status
   (the DMA refuses a descriptor that is already Cmplt) and move TAILDESC to it.
   CURDESC is not touched: the DMA is using it (as XMcdma_UpdateChanTDesc). */
void s2mm_rearm(const mmio_t *mc, int ch, const s2mm_chain_t *c, int i)
{
    c->bd[i].status = 0;
    c->bd[i].sideband = 0;
    __sync_synchronize(); /* the cleared status before the new tail */
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), s2mm_bd_phys(c, i));
}

/* Does not read PKTDROP per channel: it clears on read */
void mcdma_s2mm_print_regs(const mmio_t *mc, int nch)
{
    uint32_t csr = mmio_read(mc, S2MM_REG(MCDMA_CSR));

    printf("S2MM: CCR 0x%08X  CSR 0x%08X%s%s  CHEN 0x%08X  ERR 0x%08X  dropped (total) %u\n",
           mmio_read(mc, S2MM_REG(MCDMA_CCR)), csr,
           (csr & MCDMA_CSR_HALTED) ? " Halted" : "", (csr & MCDMA_CSR_IDLE) ? " Idle" : "",
           mmio_read(mc, S2MM_REG(MCDMA_CHEN)), mmio_read(mc, S2MM_REG(MCDMA_ERR)),
           mmio_read(mc, S2MM_REG(MCDMA_CPKTDROP)));
    for (int ch = 1; ch <= nch; ch++)
        printf("ch%d: CR 0x%08X  SR 0x%08X\n", ch,
               mmio_read(mc, S2MM_CH_REG(ch, MCDMA_CR)), mmio_read(mc, S2MM_CH_REG(ch, MCDMA_SR)));
}