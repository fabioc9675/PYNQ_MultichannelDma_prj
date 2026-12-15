/*
 * mcdma.c - Driver of the AXI MCDMA, S2MM. See mcdma.h.
 */
#include <stdio.h>
#include "mcdma.h"

static inline uint32_t lo32(uint64_t a) { return (uint32_t)a; }
static inline uint32_t hi32(uint64_t a) { return (uint32_t)(a >> 32); }

static uint64_t bd_phys(const s2mm_chan_t *c, int i)
{
    return c->bd_phys + (uint64_t)i * sizeof(mcdma_bd_t);
}

int mcdma_s2mm_reset(regs_t r)
{
    reg_write(r, S2MM_REG(MCDMA_CCR), MCDMA_CCR_RESET);
    for (int i = 0; i < 100000; i++)
        if (!(reg_read(r, S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RESET))
            return 0;
    return -1;
}

uint32_t mcdma_s2mm_dropped_total(regs_t r)
{
    return reg_read(r, S2MM_REG(MCDMA_CPKTDROP));
}

void mcdma_s2mm_print_regs(regs_t r, int nch)
{
    uint32_t csr = reg_read(r, S2MM_REG(MCDMA_CSR));

    printf("S2MM: CCR 0x%08X  CSR 0x%08X%s%s  CHEN 0x%08X  ERR 0x%08X  dropped (total) %u\n",
           reg_read(r, S2MM_REG(MCDMA_CCR)), csr,
           (csr & MCDMA_CSR_HALTED) ? " Halted" : "", (csr & MCDMA_CSR_IDLE) ? " Idle" : "",
           reg_read(r, S2MM_REG(MCDMA_CHEN)), reg_read(r, S2MM_REG(MCDMA_ERR)),
           reg_read(r, S2MM_REG(MCDMA_CPKTDROP)));
    for (int ch = 1; ch <= nch; ch++)
        printf("ch%d: CR 0x%08X  SR 0x%08X\n", ch,
               reg_read(r, S2MM_CH_REG(ch, MCDMA_CR)), reg_read(r, S2MM_CH_REG(ch, MCDMA_SR)));
}

void s2mm_chan_init(s2mm_chan_t *c, regs_t r, int ch, volatile void *bd, uint64_t bd_phys_addr,
                    volatile void *buf, uint64_t buf_phys, int n, uint32_t buf_bytes)
{
    c->regs = r;
    c->ch = ch;
    c->bd = bd;
    c->bd_phys = bd_phys_addr;
    c->buf = buf;
    c->buf_phys = buf_phys;
    c->n = n;
    c->buf_bytes = buf_bytes;
    c->next = 0;

    /* Word by word: uncached memory, no memset/memcpy */
    for (int i = 0; i < n; i++)
    {
        volatile uint32_t *w = (volatile uint32_t *)&c->bd[i];
        uint64_t next = bd_phys(c, (i + 1) % n);
        uint64_t b = buf_phys + (uint64_t)i * buf_bytes;

        for (unsigned k = 0; k < sizeof(mcdma_bd_t) / 4; k++)
            w[k] = 0;
        c->bd[i].nxtdesc = lo32(next);
        c->bd[i].nxtdesc_msb = hi32(next);
        c->bd[i].buffer_address = lo32(b);
        c->bd[i].buffer_address_msb = hi32(b);
        c->bd[i].control = buf_bytes;
    }
    for (size_t k = 0; k < (size_t)n * buf_bytes / 4; k++)
        c->buf[k] = 0xDEADBEEF;
}

void s2mm_chan_set_irq(s2mm_chan_t *c, int coalesce)
{
    uint32_t cr = reg_read(c->regs, S2MM_CH_REG(c->ch, MCDMA_CR));

    cr &= ~(MCDMA_CR_COALESCE_MASK | MCDMA_CR_IOC_IRQ | MCDMA_CR_DLY_IRQ | MCDMA_CR_ERR_IRQ);
    if (coalesce > 0)
        cr |= ((uint32_t)coalesce << MCDMA_CR_COALESCE_SHIFT) | MCDMA_CR_IOC_IRQ | MCDMA_CR_ERR_IRQ;
    else
        cr |= 1u << MCDMA_CR_COALESCE_SHIFT;
    reg_write(c->regs, S2MM_CH_REG(c->ch, MCDMA_CR), cr);
}

/* Same order as XMcDma_ChanToHw: CURDESC, RS, channel fetch, TAILDESC, CHEN. */
void s2mm_chan_start(s2mm_chan_t *c, int last)
{
    regs_t r = c->regs;
    int ch = c->ch;
    uint64_t cur = bd_phys(c, 0), tail = bd_phys(c, last);

    __sync_synchronize(); /* descriptors in memory before the DMA reads them */
    reg_write(r, S2MM_CH_REG(ch, MCDMA_CURDESC), lo32(cur));
    reg_write(r, S2MM_CH_REG(ch, MCDMA_CURDESC_MSB), hi32(cur));
    reg_write(r, S2MM_REG(MCDMA_CCR), reg_read(r, S2MM_REG(MCDMA_CCR)) | MCDMA_CCR_RS);
    reg_write(r, S2MM_CH_REG(ch, MCDMA_CR), reg_read(r, S2MM_CH_REG(ch, MCDMA_CR)) | MCDMA_CR_FETCH);
    reg_write(r, S2MM_CH_REG(ch, MCDMA_TAILDESC), lo32(tail));
    reg_write(r, S2MM_CH_REG(ch, MCDMA_TAILDESC_MSB), hi32(tail));
    reg_write(r, S2MM_REG(MCDMA_CHEN), reg_read(r, S2MM_REG(MCDMA_CHEN)) | (1u << (ch - 1)));
}

/* The DMA completes descriptors in ring order: look only at the next one. */
int s2mm_chan_next_done(s2mm_chan_t *c)
{
    int i = c->next;

    if (!(c->bd[i].status & BD_STS_CMPLT))
        return -1;
    c->next = (i + 1) % c->n;
    return i;
}

volatile uint32_t *s2mm_chan_buf(const s2mm_chan_t *c, int i)
{
    return c->buf + (size_t)i * (c->buf_bytes / 4);
}

/* Clear the status (the DMA refuses a BD that is already Cmplt) and move
   TAILDESC to it. CURDESC is never touched while the channel runs. */
void s2mm_chan_rearm(s2mm_chan_t *c, int i)
{
    uint64_t tail = bd_phys(c, i);

    c->bd[i].status = 0;
    c->bd[i].sideband = 0;
    __sync_synchronize(); /* the cleared status before the new tail */
    reg_write(c->regs, S2MM_CH_REG(c->ch, MCDMA_TAILDESC), lo32(tail));
    reg_write(c->regs, S2MM_CH_REG(c->ch, MCDMA_TAILDESC_MSB), hi32(tail));
}

/* Clear BEFORE walking the ring: a packet that completes meanwhile sets the
   bit again and is not left without an interrupt. */
uint32_t s2mm_chan_ack_irq(s2mm_chan_t *c)
{
    uint32_t sr = reg_read(c->regs, S2MM_CH_REG(c->ch, MCDMA_SR));

    reg_write(c->regs, S2MM_CH_REG(c->ch, MCDMA_SR), sr & MCDMA_SR_IRQ_MASK);
    return sr;
}

uint32_t s2mm_chan_dropped(const s2mm_chan_t *c)
{
    return reg_read(c->regs, S2MM_CH_REG(c->ch, MCDMA_PKTDROP));
}
