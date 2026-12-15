/*
 * mcdma.h - Driver of the AXI MCDMA (axi_mcdma v1.1), S2MM direction only.
 *
 * Knows only the hardware: registers, descriptors and how to start, re-arm and
 * acknowledge a channel. It does NOT open devices or allocate memory: the
 * caller gives it the register window (regs_t) and, for each channel, two
 * pieces of DMA memory with their virtual address (for the CPU) and their
 * physical address (for the DMA). So the same driver works in Linux user
 * space, in bare-metal or against a PC model.
 *
 * Built for an MCDMA with an address width of 64 bits: descriptors and
 * CURDESC/TAILDESC carry 64-bit PHYSICAL addresses (low word, then high).
 * Offsets and bits from xmcdma_hw.h (Vitis driver mcdma_v1_7).
 */
#ifndef MCDMA_H
#define MCDMA_H

#include <stddef.h>
#include <stdint.h>
#include "regs.h"

/* ---- Registers (offsets in the MCDMA window) ---- */

#define MCDMA_S2MM 0x500 /* S2MM common registers start here */
#define MCDMA_CCR 0x00
#define MCDMA_CSR 0x04
#define MCDMA_CHEN 0x08
#define MCDMA_ERR 0x10
#define MCDMA_CPKTDROP 0x14 /* packets dropped, all channels */
#define MCDMA_CR 0x40       /* per channel: + (ch - 1) * 0x40 */
#define MCDMA_SR 0x44
#define MCDMA_CURDESC 0x48
#define MCDMA_CURDESC_MSB 0x4C
#define MCDMA_TAILDESC 0x50
#define MCDMA_TAILDESC_MSB 0x54
#define MCDMA_PKTDROP 0x58 /* per channel: CLEARED ON READ */

#define S2MM_REG(off) (MCDMA_S2MM + (off))
#define S2MM_CH_REG(ch, off) (MCDMA_S2MM + (off) + ((ch) - 1) * 0x40)

#define MCDMA_CCR_RS (1u << 0)
#define MCDMA_CCR_RESET (1u << 2)
#define MCDMA_CSR_HALTED (1u << 0)
#define MCDMA_CSR_IDLE (1u << 1)
#define MCDMA_CR_FETCH (1u << 0)
#define MCDMA_CR_IOC_IRQ (1u << 5)
#define MCDMA_CR_DLY_IRQ (1u << 6)
#define MCDMA_CR_ERR_IRQ (1u << 7)
#define MCDMA_CR_COALESCE_SHIFT 16
#define MCDMA_CR_COALESCE_MASK (0xFFu << 16)
#define MCDMA_SR_IOC_IRQ (1u << 5)
#define MCDMA_SR_ERR_IRQ (1u << 7)
#define MCDMA_SR_IRQ_MASK 0xE0u /* IOC, DLY, ERR: write 1 to clear */

/* ---- Descriptor (S2MM): 64 bytes, aligned to 64 ---- */

typedef struct
{
    uint32_t nxtdesc, nxtdesc_msb;               /* 0x00 next descriptor (physical) */
    uint32_t buffer_address, buffer_address_msb; /* 0x08 buffer (physical) */
    uint32_t reserved;                           /* 0x10 */
    uint32_t control;                            /* 0x14 buffer length in bytes */
    uint32_t status;                             /* 0x18 written by the DMA */
    uint32_t sideband;                           /* 0x1C TID [31:24], TDEST [19:16], TUSER [15:0] */
    uint32_t app[8];
} mcdma_bd_t;

#define MCDMA_BD_ALIGN 64
#define S2MM_BD_BYTES(n) ((size_t)(n) * sizeof(mcdma_bd_t)) /* memory for n descriptors */

#define BD_STS_CMPLT 0x80000000u
#define BD_STS_ERR 0x70000000u
#define BD_STS_SOF 0x08000000u
#define BD_STS_EOF 0x04000000u
#define BD_STS_LEN 0x007FFFFFu

#define BD_SB_TID(sb) ((sb) >> 24)
#define BD_SB_TDEST(sb) (((sb) >> 16) & 0xF)
#define BD_SB_TUSER(sb) ((sb) & 0xFFFF)

/* ---- One S2MM channel: a ring of n descriptors, one buffer each ---- */

typedef struct
{
    regs_t regs; /* MCDMA window */
    int ch;      /* 1..16 */
    volatile mcdma_bd_t *bd;
    uint64_t bd_phys;
    volatile uint32_t *buf; /* n buffers of buf_bytes, one after the other */
    uint64_t buf_phys;
    int n;
    uint32_t buf_bytes;
    int next; /* next descriptor the DMA will complete */
} s2mm_chan_t;

/* Whole S2MM side */
int mcdma_s2mm_reset(regs_t r); /* 0 = ok, -1 = reset did not finish */
uint32_t mcdma_s2mm_dropped_total(regs_t r);
void mcdma_s2mm_print_regs(regs_t r, int nch); /* does not read PKTDROP (clears on read) */

/* One channel. bd/bd_phys: S2MM_BD_BYTES(n) bytes aligned to 64;
   buf/buf_phys: n * buf_bytes bytes. Builds the ring (last -> first) and fills
   the buffers with 0xDEADBEEF. Memory must be uncached (or flushed by the caller). */
void s2mm_chan_init(s2mm_chan_t *c, regs_t r, int ch, volatile void *bd, uint64_t bd_phys,
                    volatile void *buf, uint64_t buf_phys, int n, uint32_t buf_bytes);
void s2mm_chan_set_irq(s2mm_chan_t *c, int coalesce); /* 0 = interrupts off */
void s2mm_chan_start(s2mm_chan_t *c, int last);       /* TAILDESC = descriptor `last` */
int s2mm_chan_next_done(s2mm_chan_t *c);              /* index of the next completed BD (and moves on), or -1 */
volatile uint32_t *s2mm_chan_buf(const s2mm_chan_t *c, int i);
void s2mm_chan_rearm(s2mm_chan_t *c, int i);  /* give BD i back to the running channel */
uint32_t s2mm_chan_ack_irq(s2mm_chan_t *c);   /* clear the interrupt bits of SR; returns SR */
uint32_t s2mm_chan_dropped(const s2mm_chan_t *c); /* PKTDROP of the channel: clears on read */

#endif
