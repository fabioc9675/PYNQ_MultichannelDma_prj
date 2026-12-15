/*
 * stream8.c - Stage 2: the EIGHT PL ramps -> S2MM ch1..8, continuous.
 * Each channel has a ring of RING_BDS descriptors; every completed packet is
 * checked (status, sideband, first and last sample, TUSER) and its descriptor
 * goes back to the DMA at once.
 *
 *   sudo ./stream8 [period] [coalesce] [packets] [full]   defaults: 16 8 2000
 *     period    cycles of 10 ns per sample (8 ramps x 400/period MB/s in all)
 *     coalesce  packets per interrupt (1..64): the program sleeps on the eight
 *               UIO devices s2mm_ch1..8 between interrupts;
 *               0 = no interrupts, polling (one core at 100 %)
 *     packets   packets checked per channel (a multiple of coalesce)
 *     full      check EVERY sample: each channel gets a descriptor for every
 *               packet of the run (no ring, nothing re-armed: packets x 2 KB
 *               x 8 of DMA memory) and all the samples are checked at the end
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>
#include "common.h"
#include "dmamem.h"
#include "mcdma.h"
#include "ramps.h"
#include "uio.h"

#define RING_BDS 128      /* descriptors (and 2 KB buffers) per channel */
#define FULL_EXTRA_BDS 8  /* full mode: room for the packets a ramp ends after being stopped */
#define PKT_WORDS RAMP_PKT_WORDS
#define PKT_BYTES (PKT_WORDS * 4)

/* State of one channel: its DMA ring and what the checks found */
typedef struct
{
    s2mm_chan_t dma;
    int pkts, bad, tuser_jumps, gaps, irqs, most;
    uint32_t next_tuser, next_sample;
    double t_done;
} chan_t;

static regs_t mcdma;
static ramps_t ramps;
static chan_t chs[RAMPS_NUM + 1];
static int run_pkts, period, full;
static uint32_t ramp_mask;
static int running;
static double t0, t_end;

/* Check (and re-arm, if not full) every completed descriptor of channel ch */
static int drain(int ch)
{
    chan_t *c = &chs[ch];
    int n = 0, i;

    while (c->pkts < run_pkts && (i = s2mm_chan_next_done(&c->dma)) >= 0)
    {
        uint32_t sts = c->dma.bd[i].status, sb = c->dma.bd[i].sideband;
        volatile uint32_t *w = s2mm_chan_buf(&c->dma, i);
        uint32_t first = w[0], last = w[PKT_WORDS - 1]; /* only these two: uncached reads are slow */

        if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) ||
            (sts & BD_STS_LEN) != PKT_BYTES || BD_SB_TID(sb) != (uint32_t)ch ||
            BD_SB_TDEST(sb) != (uint32_t)(ch - 1) || RAMP_CHANNEL(first) != (uint32_t)ch ||
            RAMP_CHANNEL(last) != (uint32_t)ch)
            c->bad++;
        if (BD_SB_TUSER(sb) != (c->next_tuser & 0xFFFF))
            c->tuser_jumps++; /* whole packets missing (dropped) */
        c->next_tuser = BD_SB_TUSER(sb) + 1;
        first = RAMP_SAMPLE(first);
        last = RAMP_SAMPLE(last);
        if (first != c->next_sample || last != first + PKT_WORDS - 1)
            c->gaps++; /* samples missing before or inside the packet */
        c->next_sample = last + 1;

        if (!full)
            s2mm_chan_rearm(&c->dma, i);
        n++;
        if (++c->pkts == run_pkts)
        { /* this ramp is done: stop it */
            c->t_done = now_us() - t0;
            ramp_mask &= ~(1u << (ch - 1));
            ramps_set(&ramps, ramp_mask, period);
            running--;
            if (c->t_done > t_end)
                t_end = c->t_done;
        }
    }
    if (n > c->most)
        c->most = n;
    return n;
}

/* Full mode: every sample of the run of channel ch, in order. Each word must
   carry the channel in [31:28] and the samples [27:0] must go up by 1. A step
   of more than 1 is a hole (samples the ramp lost) if the ramp goes on from
   there (the next word is higher still); if the next word comes back down,
   that one word is wrong (corrupted), not a hole. Returns the wrong words. */
static int check_all(int ch, uint32_t *missing, int *holes, uint32_t *largest, long *first_hole)
{
    volatile uint32_t *buf = chs[ch].dma.buf; /* all the buffers, one after the other */
    long words = (long)run_pkts * PKT_WORDS;
    uint32_t prev = 0; /* last good sample */
    long k_prev = -1;  /* and its word */
    int wrong = 0;

    *missing = 0;
    *holes = 0;
    *largest = 0;
    *first_hole = -1;
    for (long k = 0; k < words; k++)
    {
        uint32_t w = buf[k], v = RAMP_SAMPLE(w); /* uncached: word by word */
        uint32_t expected = k_prev < 0 ? (uint32_t)k : prev + (uint32_t)(k - k_prev);
        int last_word = k + 1 == words;

        if (RAMP_CHANNEL(w) != (uint32_t)ch || (k_prev >= 0 && v <= prev) ||
            (v > expected && !last_word && RAMP_SAMPLE(buf[k + 1]) <= v))
        {
            wrong++;
            continue; /* a wrong word does not move prev */
        }
        if (v != expected)
        {
            uint32_t hole = v - expected;

            *missing += hole;
            (*holes)++;
            if (hole > *largest)
                *largest = hole;
            if (*first_hole < 0)
                *first_hole = k;
        }
        prev = v;
        k_prev = k;
    }
    return wrong;
}

int main(int argc, char **argv)
{
    size_t sz;
    dmamem_t mem;
    int fds[RAMPS_NUM], ready[RAMPS_NUM];
    int coalesce, ring_bds = RING_BDS, failed = 0, wakeups = 0, errors = 0;
    uint32_t dropped_total;
    double cpu0, cpu;
    struct rusage ru0, ru1;

    period = argc > 1 ? atoi(argv[1]) : 16;
    coalesce = argc > 2 ? atoi(argv[2]) : 8;
    run_pkts = argc > 3 ? atoi(argv[3]) : 2000;
    full = argc > 4 && strcmp(argv[4], "full") == 0;
    if (period < 1 || period > 65535 || coalesce < 0 || coalesce > RING_BDS / 2 || run_pkts < 1 ||
        (full && run_pkts > 20000) || (coalesce > 0 && run_pkts % coalesce != 0) || (argc > 4 && !full))
    {
        fprintf(stderr, "usage: %s [period 1..65535] [coalesce 0..%d] "
                        "[packets, a multiple of coalesce; up to 20000 with full] [full]\n",
                argv[0], RING_BDS / 2);
        return 1;
    }
    if (full)
        ring_bds = run_pkts + FULL_EXTRA_BDS;
    printf("=== stage 2: %d PL ramps -> S2MM ch1..%d, %s of %d BDs, %s ===\n", RAMPS_NUM, RAMPS_NUM,
           full ? "one BD per packet (full check)" : "rings", ring_bds,
           coalesce ? "interrupts through UIO" : "polling");

    mcdma = uio_map("mcdma", &sz);
    ramps.ctrl_gpio = uio_map("ramp_gpio", &sz);
    ramps.ovf_gpio = uio_map("ovf_gpio", &sz);
    if (mcdma == NULL || ramps.ctrl_gpio == NULL || ramps.ovf_gpio == NULL ||
        dmamem_open(&mem, RAMPS_NUM * chan_mem_bytes(ring_bds, PKT_BYTES)))
        return 1;

    /* 1. Ramps stopped, MCDMA reset (also clears any interrupt left in SR) */
    ramps_set(&ramps, 0, period);
    if (mcdma_s2mm_reset(mcdma))
    {
        printf("MCDMA reset did not finish (is the PL loaded and its clock running?)\n");
        return 1;
    }

    /* 2. With interrupts: one UIO device per channel, its interrupt enabled
          (a previous run may have left it disabled) */
    for (int ch = 1; ch <= RAMPS_NUM; ch++)
    {
        char name[16];

        fds[ch - 1] = -1;
        if (coalesce == 0)
            continue;
        snprintf(name, sizeof name, "s2mm_ch%d", ch);
        fds[ch - 1] = uio_open(name);
        if (fds[ch - 1] < 0)
            return 1;
        uio_irq_enable(fds[ch - 1]);
    }

    /* 3. One ring per channel, all its descriptors given to the DMA */
    for (int ch = 1; ch <= RAMPS_NUM; ch++)
    {
        if (chan_setup(&chs[ch].dma, &mem, mcdma, ch, ring_bds, PKT_BYTES))
            return 1;
        s2mm_chan_set_irq(&chs[ch].dma, coalesce);
        s2mm_chan_start(&chs[ch].dma, ring_bds - 1);
    }
    printf("rings at 0x%010llX .. 0x%010llX\n", (unsigned long long)chs[1].dma.bd_phys,
           (unsigned long long)(chs[RAMPS_NUM].dma.buf_phys + (uint64_t)ring_bds * PKT_BYTES));
    printf("period %d (%d ns per sample, %.0f MB/s in all), %d packets of %d bytes per channel, "
           "coalescing %d: ramps alone %.0f us\n",
           period, period * 10, RAMPS_NUM * 400.0 / period, run_pkts, PKT_BYTES, coalesce,
           (double)run_pkts * PKT_WORDS * period / 100);

    /* 4. Start the eight ramps together */
    running = RAMPS_NUM;
    ramp_mask = (1u << RAMPS_NUM) - 1;
    getrusage(RUSAGE_SELF, &ru0);
    cpu0 = cpu_us();
    t0 = now_us();
    ramps_set(&ramps, ramp_mask, period);
    while (running > 0)
    {
        if (coalesce == 0)
        { /* polling: look at every ring, all the time */
            for (int ch = 1; ch <= RAMPS_NUM; ch++)
                drain(ch);
            if (now_us() - t0 > 10e6)
            {
                printf("timeout\n");
                break;
            }
            continue;
        }
        /* interrupts: sleep until one or more channels interrupt */
        int got = uio_irq_wait_any(fds, RAMPS_NUM, 1000, ready);

        if (got <= 0)
        {
            printf("%s\n", got == 0 ? "timeout: no interrupt in 1 s" : "waiting for interrupts failed");
            break;
        }
        wakeups++;
        for (int ch = 1; ch <= RAMPS_NUM; ch++)
        {
            if (!ready[ch - 1])
                continue;
            chs[ch].irqs++;
            if (s2mm_chan_ack_irq(&chs[ch].dma) & MCDMA_SR_ERR_IRQ) /* clear BEFORE walking the ring */
                errors++;
            drain(ch);
            uio_irq_enable(fds[ch - 1]);
            if (chs[ch].pkts == run_pkts)
            {
                uio_close(fds[ch - 1]);
                fds[ch - 1] = -1; /* skipped from now on */
            }
        }
    }
    cpu = cpu_us() - cpu0;
    getrusage(RUSAGE_SELF, &ru1);
    ramps_set(&ramps, 0, period);
    if (running > 0)
        t_end = now_us() - t0;
    usleep(5000); /* each ramp ends its packet: it lands in a free descriptor */

    /* 5. Results */
    for (int ch = 1; ch <= RAMPS_NUM; ch++)
    {
        chan_t *c = &chs[ch];

        printf("ch%d: %d/%d packets, done at %.0f us, %d interrupts (up to %d packets each), bad %d, "
               "TUSER jumps %d, gaps %d, last sample %u, ramp overflow %u\n",
               ch, c->pkts, run_pkts, c->t_done, c->irqs, c->most, c->bad, c->tuser_jumps, c->gaps,
               c->next_sample - 1, ramps_overflow(&ramps, ch));
        if (c->pkts != run_pkts || c->bad || c->tuser_jumps || c->gaps ||
            c->next_sample != (uint32_t)run_pkts * PKT_WORDS)
            failed++;
    }
    dropped_total = mcdma_s2mm_dropped_total(mcdma);
    printf("total: %d packets, %.0f bytes in %.0f us = %.0f MB/s, dropped by S2MM %u, error interrupts %d\n",
           RAMPS_NUM * run_pkts, (double)RAMPS_NUM * run_pkts * PKT_BYTES, t_end,
           (double)RAMPS_NUM * run_pkts * PKT_BYTES / t_end, dropped_total, errors);
    printf("CPU: %.0f us of %.0f us (%.1f %%), %d wake-ups, %ld voluntary context switches\n",
           cpu, t_end, 100.0 * cpu / t_end, wakeups, ru1.ru_nvcsw - ru0.ru_nvcsw);
    mcdma_s2mm_print_regs(mcdma, RAMPS_NUM);

    /* 6. Full mode: every sample, now that the run is over */
    if (full)
    {
        double tc = now_us();

        printf("full check: every sample of the %d packets of each channel\n", run_pkts);
        for (int ch = 1; ch <= RAMPS_NUM; ch++)
        {
            uint32_t missing, largest;
            int holes, wrong;
            long first_hole;

            wrong = check_all(ch, &missing, &holes, &largest, &first_hole);
            printf("ch%d: %ld words, wrong %d, missing samples %u in %d holes (largest %u)", ch,
                   (long)run_pkts * PKT_WORDS, wrong, missing, holes, largest);
            if (first_hole >= 0)
                printf(", first hole at word %ld (packet %ld)", first_hole, first_hole / PKT_WORDS);
            printf("\n");
            if (wrong || missing)
                failed++;
        }
        printf("full check took %.0f us\n", now_us() - tc);
    }

    for (int ch = 1; ch <= RAMPS_NUM; ch++)
        if (fds[ch - 1] >= 0)
            uio_close(fds[ch - 1]);
    dmamem_close(&mem);
    if (failed || dropped_total || errors)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
