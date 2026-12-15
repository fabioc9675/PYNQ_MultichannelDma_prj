/*
 * mcdma_user.h - AXI MCDMA (S2MM) from Linux user space, without a kernel driver.
 *
 * Two layers:
 *   - Platform (pynq_mem.c): register windows through /dev/mem, and DMA memory
 *     from the CMA through XRT (the zocl driver, as PYNQ does). Every block has
 *     two addresses: a virtual one for the CPU and a physical one for the DMA.
 *     On PetaLinux only this layer changes (u-dma-buf).
 *   - MCDMA (mcdma_user.c): reset, descriptor chains, channel start.
 *     The descriptors (NXTDESC, BUFFER_ADDRESS) and the CURDESC/TAILDESC
 *     registers always hold PHYSICAL addresses.
 *
 * Offsets and bits from xmcdma_hw.h (Vitis driver mcdma_v1_7).
 */
#ifndef MCDMA_USER_H
#define MCDMA_USER_H

#include <stddef.h>
#include <stdint.h>

/* ---------------- Platform layer ---------------- */

/* A window of physical address space (registers of an IP) */
typedef struct
{
    volatile uint32_t *regs; /* virtual address */
    uint32_t phys;           /* physical base address */
    size_t size;
} mmio_t;

int mmio_open(mmio_t *m, uint32_t phys, size_t size);
void mmio_close(mmio_t *m);

static inline uint32_t mmio_read(const mmio_t *m, uint32_t off)
{
    return m->regs[off / 4];
}

static inline void mmio_write(const mmio_t *m, uint32_t off, uint32_t val)
{
    m->regs[off / 4] = val;
}

/* DMA memory: one physically contiguous buffer, mapped without CPU cache,
   so no flush/invalidate is needed. Blocks are carved from it in order
   (bump allocator). */
typedef struct
{
    void *dev, *bo;         /* platform handles (XRT device and buffer) */
    volatile uint8_t *virt; /* virtual address of the whole buffer */
    uint32_t phys;          /* physical address of the whole buffer */
    size_t size;
    size_t used;
} dmamem_t;

int dmamem_open(dmamem_t *d, size_t size);
void dmamem_close(dmamem_t *d);
/* Returns the virtual address of `bytes` bytes aligned to `align` (power of 2),
   and their physical address in *phys; NULL if the buffer is full. */
volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint32_t *phys);

/* ---------------- MCDMA layer (S2MM) ---------------- */

/* This design has S2MM only: its registers start at 0x500 */
#define MCDMA_S2MM 0x500
#define MCDMA_CCR 0x00  /* common control */
#define MCDMA_CSR 0x04  /* common status */
#define MCDMA_CHEN 0x08 /* channel enable, bit ch-1 */
#define MCDMA_ERR 0x10
#define MCDMA_CPKTDROP 0x14 /* packets dropped, all channels (not cleared on read) */
#define MCDMA_CR 0x40       /* per channel, + (ch-1) * 0x40 */
#define MCDMA_SR 0x44
#define MCDMA_CURDESC 0x48
#define MCDMA_TAILDESC 0x50
#define MCDMA_PKTDROP 0x58 /* packets dropped by the channel: CLEARED ON READ */

#define MCDMA_CCR_RS (1u << 0)
#define MCDMA_CCR_RESET (1u << 2)
#define MCDMA_CR_FETCH (1u << 0)
#define MCDMA_CR_IOC_IRQ (1u << 5) /* interrupt every COALESCE packets */
#define MCDMA_CR_DLY_IRQ (1u << 6) /* interrupt when the delay timer expires */
#define MCDMA_CR_ERR_IRQ (1u << 7) /* interrupt on error */
#define MCDMA_CR_COALESCE_SHIFT 16 /* [23:16] packets per interrupt, 1..255 */
#define MCDMA_CR_COALESCE_MASK (0xFFu << 16)
#define MCDMA_SR_IRQ_MASK 0xE0u /* IOC, DLY, ERR in SR: write 1 to clear */
#define MCDMA_SR_ERR_IRQ (1u << 7)
#define MCDMA_CSR_HALTED (1u << 0)
#define MCDMA_CSR_IDLE (1u << 1)

#define S2MM_REG(off) (MCDMA_S2MM + (off))
#define S2MM_CH_REG(ch, off) (MCDMA_S2MM + (off) + ((ch) - 1) * 0x40)

/* S2MM descriptor: 64 bytes, aligned to 64 */
typedef struct
{
    uint32_t nxtdesc;            /* 0x00 physical address of the next descriptor */
    uint32_t nxtdesc_msb;        /* 0x04 */
    uint32_t buffer_address;     /* 0x08 physical address of the buffer */
    uint32_t buffer_address_msb; /* 0x0C */
    uint32_t reserved;           /* 0x10 */
    uint32_t control;            /* 0x14 buffer length in bytes */
    uint32_t status;             /* 0x18 written by the DMA */
    uint32_t sideband;           /* 0x1C TID [31:24], TDEST [19:16], TUSER [15:0] */
    uint32_t app[8];             /* 0x20 .. 0x3C */
} mcdma_bd_t;

#define BD_STS_CMPLT 0x80000000u
#define BD_STS_ERR 0x70000000u
#define BD_STS_SOF 0x08000000u
#define BD_STS_EOF 0x04000000u
#define BD_STS_LEN 0x007FFFFFu /* bytes received */

/* A chain of n descriptors with one buffer of buf_bytes each (the last
   points back to the first, but TAILDESC stops the channel there) */
typedef struct
{
    volatile mcdma_bd_t *bd; /* n descriptors, virtual */
    uint32_t bd_phys;
    volatile uint32_t *buf; /* n * buf_bytes, virtual */
    uint32_t buf_phys;
    int n;
    uint32_t buf_bytes;
} s2mm_chain_t;

int mcdma_s2mm_reset(const mmio_t *mc);
int s2mm_chain_init(s2mm_chain_t *c, dmamem_t *d, int n, uint32_t buf_bytes);
uint32_t s2mm_bd_phys(const s2mm_chain_t *c, int i);
void mcdma_s2mm_start(const mmio_t *mc, int ch, const s2mm_chain_t *c);
void s2mm_rearm(const mmio_t *mc, int ch, const s2mm_chain_t *c, int i);
void mcdma_s2mm_print_regs(const mmio_t *mc, int nch);

#endif