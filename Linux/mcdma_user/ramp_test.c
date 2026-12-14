/*
 * ramp_test.c - Iteration 3, stage 1: one PL ramp -> S2MM channel 1,
 * from C in Linux user space (/dev/mem + XRT), by polling.
 * The same test as Vitis stage 1 and PYNQ cell 4.
 *
 * Needs the overlay mcdma_ramp.bit loaded (PYNQ).
 * Build: make        Run: sudo ./ramp_test
 */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "mcdma_user.h"

#define MCDMA_PHYS 0x43C00000u
#define GPIO_PHYS 0x41200000u
#define WINDOW 0x10000u
#define DMA_BYTES (4u << 20) /* 4 MB of CMA for descriptors and buffers */

#define RAMP_CH 1
#define NUM_PKTS 8
#define PKT_WORDS 512   /* generic PKT_WORDS of axis_ramp */
#define RAMP_PERIOD 100 /* cycles of 10 ns per sample */

/* AXI GPIO: channel 1 (out) = ctrl of the 4 ramps, channel 2 (in) = overflows */
#define GPIO_DATA 0x00
#define GPIO2_DATA 0x08
#define CTRL_WORD(en, per) ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static unsigned ramp_overflow(const mmio_t *gpio, int ch)
{
    return (mmio_read(gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFFu;
}

int main(void)
{
    mmio_t mcdma, gpio;
    dmamem_t mem;
    s2mm_chain_t rx;
    double t0, t1;
    int done = 0, bad = 0, tuser_wrong = 0, wrong_ch = 0, gaps = 0;
    uint32_t first = 0, prev = 0, dropped;
    long long lost = 0;

    printf("=== Iteration 3, stage 1: PL ramp -> S2MM ch%d, C in Linux user space ===\n", RAMP_CH);
    if (mmio_open(&mcdma, MCDMA_PHYS, WINDOW) || mmio_open(&gpio, GPIO_PHYS, WINDOW) || dmamem_open(&mem, DMA_BYTES))
        return 1;
    printf("MCDMA at 0x%08X, GPIO at 0x%08X (/dev/mem)\n", mcdma.phys, gpio.phys);
    printf("DMA memory (CMA through XRT): phys 0x%08X, %zu bytes, uncached\n", mem.phys, mem.size);

    /* 1. Ramps stopped, MCDMA reset */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma))
    {
        printf("MCDMA reset did not finish\n");
        return 1;
    }
    printf("after reset:\n");
    mcdma_s2mm_print_regs(&mcdma, 1);

    /* 2. One descriptor per packet, at physical addresses of the DMA memory */
    if (s2mm_chain_init(&rx, &mem, NUM_PKTS, PKT_WORDS * 4))
        return 1;
    printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", RAMP_CH, NUM_PKTS, rx.bd_phys, rx.buf_phys);
    mcdma_s2mm_start(&mcdma, RAMP_CH, &rx);

    /* 3. Start the ramp, poll the last descriptor, stop the ramp
          (it finishes the packet in progress, which is dropped: no BD left) */
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(1u << (RAMP_CH - 1), RAMP_PERIOD));
    while (!(rx.bd[NUM_PKTS - 1].status & BD_STS_CMPLT) && now_us() - t0 < 1e6)
        ;
    t1 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    usleep(2000);

    /* 4. Check descriptors, sideband and samples */
    for (int i = 0; i < NUM_PKTS; i++)
    {
        uint32_t sts = rx.bd[i].status, sb = rx.bd[i].sideband;
        volatile uint32_t *d = rx.buf + i * PKT_WORDS;

        if (sts & BD_STS_CMPLT)
            done++;
        if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != RAMP_CH || ((sb >> 16) & 0xF) != RAMP_CH - 1)
            bad++;
        if ((sb & 0xFFFF) != (uint32_t)i)
            tuser_wrong++;
        for (int k = 0; k < PKT_WORDS; k++)
        {
            uint32_t w = d[k], s = w & 0x0FFFFFFF; /* TDATA = channel [31:28] & sample [27:0] */

            if ((w >> 28) != RAMP_CH)
                wrong_ch++;
            if (i == 0 && k == 0)
            {
                first = s;
            }
            else if (s != prev + 1)
            { /* a discontinuity */
                gaps++;
                if (s > prev)
                    lost += s - prev - 1; /* samples that never arrived */
            }
            prev = s;
        }
        printf("  BD %d: STATUS 0x%08X %u bytes | TID %u TDEST %u TUSER %u | 0x%08X .. 0x%08X\n",
               i, sts, sts & BD_STS_LEN, sb >> 24, (sb >> 16) & 0xF, sb & 0xFFFF,
               d[0], d[PKT_WORDS - 1]);
    }
    dropped = mmio_read(&mcdma, S2MM_CH_REG(RAMP_CH, MCDMA_PKTDROP)); /* read once: it clears */
    printf("ch%d: %d/%d packets in %.0f us (ramp alone %d us), bad %d, TUSER wrong %d, "
           "wrong channel %d, first sample %u, gaps %d, samples lost %lld, ramp overflow %u, "
           "dropped after the last BD %u\n",
           RAMP_CH, done, NUM_PKTS, t1 - t0, NUM_PKTS * PKT_WORDS * RAMP_PERIOD / 100, bad,
           tuser_wrong, wrong_ch, first, gaps, lost, ramp_overflow(&gpio, RAMP_CH), dropped);
    mcdma_s2mm_print_regs(&mcdma, 1);

    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (done == NUM_PKTS && !bad && !tuser_wrong && !wrong_ch && first == 0 && !gaps)
    {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}