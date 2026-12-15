/*
 * mcdma8.h - AXI MCDMA (S2MM only) from Linux user space on the KR260 (Zynq
 * UltraScale+), without a kernel driver for the MCDMA.
 *
 * Platform (mcdma8.c, first half):
 *   - Registers of the MCDMA and the two AXI GPIO: UIO devices with a `reg`
 *     (mcdma, ramp_gpio, ovf_gpio), mapped with mmap() of /dev/uioN.
 *   - Interrupts: one UIO device per S2MM channel (s2mm_ch1..8).
 *   - DMA memory: a buffer object of XRT (driver zocl, from the CMA),
 *     physically contiguous and mapped without CPU cache: no flush/invalidate.
 * MCDMA (mcdma8.c, second half): reset, descriptor rings, start, re-arm.
 *   The descriptors and CURDESC/TAILDESC hold PHYSICAL addresses, 64 bits
 *   (the MCDMA is built with an address width of 64).
 *
 * Offsets and bits from xmcdma_hw.h (Vitis driver mcdma_v1_7).
 */
#ifndef MCDMA8_H
#define MCDMA8_H

#include <stddef.h>
#include <stdint.h>

/* ---------------- Platform ---------------- */

typedef volatile uint32_t *regs_t; /* a mapped register window */

static inline uint32_t reg_read(regs_t r, uint32_t off) { return r[off / 4]; }
static inline void reg_write(regs_t r, uint32_t off, uint32_t v) { r[off / 4] = v; }

int uio_find(const char *name);                   /* N of /dev/uioN, or -1 */
int uio_open(const char *name);                   /* fd of /dev/uioN, or -1 */
regs_t uio_map(const char *name, size_t *size);   /* map0 of that device, or NULL */
void uio_irq_enable(int fd);                      /* write 1: interrupt on again */
int uio_irq_wait(int fd);                         /* read: block until it comes */

typedef struct
{
    void *dev, *bo;         /* XRT device and buffer object */
    volatile uint8_t *virt; /* virtual address of the whole buffer */
    uint64_t phys;          /* physical address of the whole buffer */
    size_t size;
    size_t used;
} dmamem_t;

int dmamem_open(dmamem_t *d, size_t size);
void dmamem_close(dmamem_t *d);
/* `bytes` aligned to `align` (power of 2): virtual address, physical in *phys */
volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint64_t *phys);

/* ---------------- MCDMA (S2MM) ---------------- */

#define MCDMA_S2MM 0x500 /* S2MM registers (also with MM2S disabled) */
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

#define MCDMA_CCR_RS (1u << 0)
#define MCDMA_CCR_RESET (1u << 2)
#define MCDMA_CR_FETCH (1u << 0)
#define MCDMA_CR_IOC_IRQ (1u << 5)
#define MCDMA_CR_DLY_IRQ (1u << 6)
#define MCDMA_CR_ERR_IRQ (1u << 7)
#define MCDMA_CR_COALESCE_SHIFT 16
#define MCDMA_CR_COALESCE_MASK (0xFFu << 16)
#define MCDMA_SR_IRQ_MASK 0xE0u /* IOC, DLY, ERR: write 1 to clear */
#define MCDMA_SR_ERR_IRQ (1u << 7)
#define MCDMA_CSR_HALTED (1u << 0)
#define MCDMA_CSR_IDLE (1u << 1)

#define S2MM_REG(off) (MCDMA_S2MM + (off))
#define S2MM_CH_REG(ch, off) (MCDMA_S2MM + (off) + ((ch) - 1) * 0x40)

typedef struct /* S2MM descriptor: 64 bytes, aligned to 64 */
{
    uint32_t nxtdesc, nxtdesc_msb;               /* 0x00 next descriptor (physical) */
    uint32_t buffer_address, buffer_address_msb; /* 0x08 buffer (physical) */
    uint32_t reserved;                           /* 0x10 */
    uint32_t control;                            /* 0x14 buffer length in bytes */
    uint32_t status;                             /* 0x18 written by the DMA */
    uint32_t sideband;                           /* 0x1C TID [31:24], TDEST [19:16], TUSER [15:0] */
    uint32_t app[8];
} mcdma_bd_t;

#define BD_STS_CMPLT 0x80000000u
#define BD_STS_ERR 0x70000000u
#define BD_STS_SOF 0x08000000u
#define BD_STS_EOF 0x04000000u
#define BD_STS_LEN 0x007FFFFFu

typedef struct /* a ring of n descriptors, one buffer of buf_bytes each */
{
    volatile mcdma_bd_t *bd;
    uint64_t bd_phys;
    volatile uint32_t *buf;
    uint64_t buf_phys;
    int n;
    uint32_t buf_bytes;
} s2mm_ring_t;

int mcdma_s2mm_reset(regs_t mc);
int s2mm_ring_init(s2mm_ring_t *r, dmamem_t *d, int n, uint32_t buf_bytes);
uint64_t s2mm_bd_phys(const s2mm_ring_t *r, int i);
void s2mm_set_irq(regs_t mc, int ch, int coalesce); /* coalesce 0 = interrupts off */
void s2mm_start(regs_t mc, int ch, const s2mm_ring_t *r, int last);
void s2mm_rearm(regs_t mc, int ch, const s2mm_ring_t *r, int i);
void mcdma_s2mm_print_regs(regs_t mc, int nch);

#endif
