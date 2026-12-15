/*
 * stream_test.c - Iteration 3, stage 2: the four PL ramps -> S2MM ch1..4,
 * continuous, from C in Linux user space, by polling.
 * Each channel has a ring of RING_BDS descriptors. When one completes, the
 * packet is checked (status, sideband, first and last sample) and the
 * descriptor goes back to the DMA at once (s2mm_rearm). Like Vitis stage 3,
 * but polling instead of interrupts.
 *
 * Needs the overlay loaded (sudo bash load_overlay.sh).
 * Build: make        Run: sudo ./stream_test
 */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "mcdma_user.h"

#define MCDMA_PHYS 0x43C00000u
#define GPIO_PHYS 0x41200000u
#define WINDOW 0x10000u
#define DMA_BYTES (4u << 20)

#define NUM_RAMPS 4
#define RING_BDS 128  /* descriptors (and 2 KB buffers) per channel: 5 ms of margin */
#define RUN_PKTS 2000 /* packets checked per channel */
#define PKT_WORDS 512
#define RAMP_PERIOD 8 /* 80 ns per sample: 50 MB/s per ramp, 200 MB/s in all */

#define GPIO_DATA 0x00
#define GPIO2_DATA 0x08
#define CTRL_WORD(en, per) ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

int main(void)
{
    mmio_t mcdma, gpio;
    dmamem_t mem;
    s2mm_chain_t rx[NUM_RAMPS + 1];
    int next[NUM_RAMPS + 1] = {0}; /* next descriptor to complete, per channel */
    int pkts[NUM_RAMPS + 1] = {0}, bad[NUM_RAMPS + 1] = {0};
    int tuser_jumps[NUM_RAMPS + 1] = {0}, gaps[NUM_RAMPS + 1] = {0};
    uint32_t next_tuser[NUM_RAMPS + 1] = {0}, next_sample[NUM_RAMPS + 1] = {0};
    double t_done[NUM_RAMPS + 1] = {0};
    uint32_t mask = (1u << NUM_RAMPS) - 1, dropped_total, ovf;
    int running = NUM_RAMPS, failed = 0;
    double t0, t_end = 0;

    printf("=== Iteration 3, stage 2: %d PL ramps -> S2MM ch1..%d, ring of %d BDs per channel (polling) ===\n",
           NUM_RAMPS, NUM_RAMPS, RING_BDS);
    if (mmio_open(&mcdma, MCDMA_PHYS, WINDOW) || mmio_open(&gpio, GPIO_PHYS, WINDOW) || dmamem_open(&mem, DMA_BYTES))
        return 1;

    /* 1. Ramps stopped, MCDMA reset */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma))
    {
        printf("MCDMA reset did not finish\n");
        return 1;
    }

    /* 2. One ring per channel, all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (s2mm_chain_init(&rx[ch], &mem, RING_BDS, PKT_WORDS * 4))
            return 1;
        mcdma_s2mm_start(&mcdma, ch, &rx[ch]);
        printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", ch, RING_BDS, rx[ch].bd_phys, rx[ch].buf_phys);
    }
    printf("period %d (%d ns per sample), %d packets of %d bytes per channel: ramps alone %d us\n",
           RAMP_PERIOD, RAMP_PERIOD * 10, RUN_PKTS, PKT_WORDS * 4, RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100);

    /* 3. Start the four ramps together, then poll the rings */
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
    while (running > 0 && now_us() - t0 < 2e6)
    {
        for (int ch = 1; ch <= NUM_RAMPS; ch++)
        {
            s2mm_chain_t *c = &rx[ch];
            int i = next[ch];
            uint32_t sts, sb, first, last;
            volatile uint32_t *w;

            if (pkts[ch] == RUN_PKTS || !(c->bd[i].status & BD_STS_CMPLT))
                continue;

            sts = c->bd[i].status;
            sb = c->bd[i].sideband;
            w = c->buf + i * PKT_WORDS;
            first = w[0];            /* only the first and the last word: */
            last = w[PKT_WORDS - 1]; /* uncached reads are slow */

            if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != (uint32_t)ch || ((sb >> 16) & 0xF) != (uint32_t)(ch - 1) || (first >> 28) != (uint32_t)ch || (last >> 28) != (uint32_t)ch)
                bad[ch]++;
            if ((sb & 0xFFFF) != (next_tuser[ch] & 0xFFFF))
                tuser_jumps[ch]++; /* whole packets missing (dropped) */
            next_tuser[ch] = (sb & 0xFFFF) + 1;
            first &= 0x0FFFFFFF;
            last &= 0x0FFFFFFF;
            if (first != next_sample[ch] || last != first + PKT_WORDS - 1)
                gaps[ch]++; /* samples missing before or inside */
            next_sample[ch] = last + 1;

            s2mm_rearm(&mcdma, ch, c, i); /* the descriptor goes back at once */
            next[ch] = (i + 1) % RING_BDS;
            if (++pkts[ch] == RUN_PKTS)
            { /* this ramp is done: stop it */
                t_done[ch] = now_us() - t0;
                mask &= ~(1u << (ch - 1));
                mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
                running--;
                if (t_done[ch] > t_end)
                    t_end = t_done[ch];
            }
        }
    }
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (running > 0)
        t_end = now_us() - t0; /* timeout: some channel did not finish */
    usleep(2000);              /* each ramp ends its packet: it lands in a free descriptor */

    /* 4. Results */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        ovf = (mmio_read(&gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFF;
        printf("ch%d: %d/%d packets, done at %.0f us, bad %d, TUSER jumps %d, gaps %d, "
               "last sample %u, ramp overflow %u\n",
               ch, pkts[ch], RUN_PKTS, t_done[ch], bad[ch], tuser_jumps[ch], gaps[ch],
               next_sample[ch] - 1, ovf);
        if (pkts[ch] != RUN_PKTS || bad[ch] || tuser_jumps[ch] || gaps[ch] || next_sample[ch] != (uint32_t)RUN_PKTS * PKT_WORDS)
            failed++;
    }
    dropped_total = mmio_read(&mcdma, S2MM_REG(MCDMA_CPKTDROP));
    printf("total: %d packets, %u bytes in %.0f us = %.0f MB/s, dropped by S2MM %u\n",
           NUM_RAMPS * RUN_PKTS, (unsigned)(NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4), t_end,
           NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4 / t_end, dropped_total);
    mcdma_s2mm_print_regs(&mcdma, NUM_RAMPS);

    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (failed || dropped_total)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}