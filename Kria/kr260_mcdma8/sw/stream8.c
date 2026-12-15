/*
 * stream8.c - KR260, stage 2: the EIGHT PL ramps -> S2MM ch1..8, continuous.
 * Each channel has a ring of RING_BDS descriptors; every completed packet is
 * checked (status, sideband, first and last sample, TUSER) and its descriptor
 * goes back to the DMA at once.
 *
 *   sudo ./stream8 [period] [coalesce] [packets] [full]   defaults: 16 8 2000
 *     period    cycles of 10 ns per sample (8 ramps x 400/period MB/s in all)
 *     coalesce  packets per interrupt (1..64): the program sleeps in poll()
 *               on the eight UIO devices s2mm_ch1..8 between interrupts;
 *               0 = no interrupts, polling (one core at 100 %)
 *     packets   packets checked per channel (a multiple of coalesce)
 *     full      check EVERY sample: each channel gets a descriptor for every
 *               packet of the run (no ring, nothing re-armed: packets x 2 KB
 *               x 8 of DMA memory) and all the samples are checked at the end
 */
#include <poll.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "mcdma8.h"

#define NUM_RAMPS 8
#define RING_BDS 128 /* descriptors (and 2 KB buffers) per channel */
#define PKT_WORDS 512
#define DMA_BYTES (8u << 20)
#define FULL_EXTRA_BDS 8 /* full mode: room for the packets a ramp ends after being stopped */

#define GPIO_DATA 0x00  /* ramp_gpio ch1: ctrl */
#define GPIO2_DATA 0x08 /* ramp_gpio ch2: overflow of ramps 1..4 (ovf_gpio: 5..8) */
#define CTRL_WORD(en, per) ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static double cpu_us(void) /* CPU time of this process (user + kernel) */
{
    struct timespec t;

    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* State of one channel */
typedef struct
{
    s2mm_ring_t ring;
    int next; /* next descriptor to complete */
    int pkts, bad, tuser_jumps, gaps, irqs, most;
    uint32_t next_tuser, next_sample;
    double t_done;
} chan_t;

static regs_t mcdma, gpio, ovf;
static chan_t chs[NUM_RAMPS + 1];
static int run_pkts, period;
static int ring_bds = RING_BDS; /* descriptors per channel */
static int full;                /* full mode: no re-arm, every sample checked at the end */
static uint32_t ramp_mask;
static int running;
static double t0, t_end;

/* Check and re-arm every completed descriptor of channel ch; returns how many */
static int drain(int ch)
{
    chan_t *c = &chs[ch];
    int n = 0;

    while (c->pkts < run_pkts && (c->ring.bd[c->next].status & BD_STS_CMPLT))
    {
        int i = c->next;
        uint32_t sts = c->ring.bd[i].status, sb = c->ring.bd[i].sideband;
        volatile uint32_t *w = c->ring.buf + i * PKT_WORDS;
        uint32_t first = w[0], last = w[PKT_WORDS - 1]; /* only these two: uncached reads are slow */

        if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != (uint32_t)ch || ((sb >> 16) & 0xF) != (uint32_t)(ch - 1) || (first >> 28) != (uint32_t)ch || (last >> 28) != (uint32_t)ch)
            c->bad++;
        if ((sb & 0xFFFF) != (c->next_tuser & 0xFFFF))
            c->tuser_jumps++; /* whole packets missing (dropped) */
        c->next_tuser = (sb & 0xFFFF) + 1;
        first &= 0x0FFFFFFF;
        last &= 0x0FFFFFFF;
        if (first != c->next_sample || last != first + PKT_WORDS - 1)
            c->gaps++; /* samples missing before or inside the packet */
        c->next_sample = last + 1;

        if (!full)
            s2mm_rearm(mcdma, ch, &c->ring, i);
        c->next = (i + 1) % ring_bds;
        n++;
        if (++c->pkts == run_pkts)
        { /* this ramp is done: stop it */
            c->t_done = now_us() - t0;
            ramp_mask &= ~(1u << (ch - 1));
            reg_write(gpio, GPIO_DATA, CTRL_WORD(ramp_mask, period));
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
    chan_t *c = &chs[ch];
    uint32_t prev = 0; /* last good sample */
    long k_prev = -1;  /* and its word */
    int wrong = 0;

    *missing = 0;
    *holes = 0;
    *largest = 0;
    *first_hole = -1;
    for (long k = 0; k < (long)run_pkts * PKT_WORDS; k++)
    {
        uint32_t w = c->ring.buf[k], v = w & 0x0FFFFFFF; /* uncached: word by word */
        uint32_t expected = k_prev < 0 ? (uint32_t)k : prev + (uint32_t)(k - k_prev);
        int last_word = k + 1 == (long)run_pkts * PKT_WORDS;

        if ((w >> 28) != (uint32_t)ch || (k_prev >= 0 && v <= prev) ||
            (v > expected && !last_word && (c->ring.buf[k + 1] & 0x0FFFFFFF) <= v))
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

static unsigned overflow_of(int ch)
{
    uint32_t v = ch <= 4 ? reg_read(gpio, GPIO2_DATA) : reg_read(ovf, GPIO_DATA);

    return (v >> (8 * ((ch - 1) % 4))) & 0xFF;
}

int main(int argc, char **argv)
{
    size_t sz;
    dmamem_t mem;
    struct pollfd pfd[NUM_RAMPS];
    int coalesce, failed = 0, wakeups = 0, errors = 0;
    uint32_t dropped_total;
    double cpu0, cpu;
    struct rusage ru0, ru1;

    period = argc > 1 ? atoi(argv[1]) : 16;
    coalesce = argc > 2 ? atoi(argv[2]) : 8;
    run_pkts = argc > 3 ? atoi(argv[3]) : 2000;
    full = argc > 4 && strcmp(argv[4], "full") == 0;
    if (period < 1 || period > 65535 || coalesce < 0 || coalesce > RING_BDS / 2 || run_pkts < 1 || (full && run_pkts > 20000) || (coalesce > 0 && run_pkts % coalesce != 0) || (argc > 4 && !full))
    {
        fprintf(stderr, "usage: %s [period 1..65535] [coalesce 0..%d] [packets, a multiple of coalesce; up to 20000 with full] [full]\n",
                argv[0], RING_BDS / 2);
        return 1;
    }
    if (full)
        ring_bds = run_pkts + FULL_EXTRA_BDS;
    printf("=== KR260 stage 2: %d PL ramps -> S2MM ch1..%d, %s of %d BDs, %s ===\n", NUM_RAMPS,
           NUM_RAMPS, full ? "one BD per packet (full check)" : "rings", ring_bds,
           coalesce ? "interrupts through UIO" : "polling");

    mcdma = uio_map("mcdma", &sz);
    gpio = uio_map("ramp_gpio", &sz);
    ovf = uio_map("ovf_gpio", &sz);
    if (mcdma == NULL || gpio == NULL || ovf == NULL ||
        dmamem_open(&mem, full ? (size_t)NUM_RAMPS * ring_bds * (sizeof(mcdma_bd_t) + PKT_WORDS * 4) + 4096 : DMA_BYTES))
        return 1;

    /* 1. Ramps stopped, MCDMA reset (also clears any interrupt left in SR) */
    reg_write(gpio, GPIO_DATA, CTRL_WORD(0, period));
    if (mcdma_s2mm_reset(mcdma))
    {
        printf("MCDMA reset did not finish (is the PL loaded and its clock running?)\n");
        return 1;
    }

    /* 2. With interrupts: one UIO device per channel, its interrupt enabled
          (a previous run may have left it disabled) */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        char name[16];

        pfd[ch - 1].fd = -1;
        pfd[ch - 1].events = POLLIN;
        if (coalesce == 0)
            continue;
        snprintf(name, sizeof name, "s2mm_ch%d", ch);
        pfd[ch - 1].fd = uio_open(name);
        if (pfd[ch - 1].fd < 0)
            return 1;
        uio_irq_enable(pfd[ch - 1].fd);
    }

    /* 3. One ring per channel, all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (s2mm_ring_init(&chs[ch].ring, &mem, ring_bds, PKT_WORDS * 4))
            return 1;
        s2mm_set_irq(mcdma, ch, coalesce);
        s2mm_start(mcdma, ch, &chs[ch].ring, ring_bds - 1);
    }
    printf("rings at 0x%010llX .. 0x%010llX\n", (unsigned long long)chs[1].ring.bd_phys,
           (unsigned long long)(chs[NUM_RAMPS].ring.buf_phys + (uint64_t)ring_bds * PKT_WORDS * 4));
    printf("period %d (%d ns per sample, %.0f MB/s in all), %d packets of %d bytes per channel, "
           "coalescing %d: ramps alone %.0f us\n",
           period, period * 10, NUM_RAMPS * 400.0 / period, run_pkts, PKT_WORDS * 4, coalesce,
           (double)run_pkts * PKT_WORDS * period / 100);

    /* 4. Start the eight ramps together */
    running = NUM_RAMPS;
    ramp_mask = (1u << NUM_RAMPS) - 1;
    getrusage(RUSAGE_SELF, &ru0);
    cpu0 = cpu_us();
    t0 = now_us();
    reg_write(gpio, GPIO_DATA, CTRL_WORD(ramp_mask, period));
    while (running > 0)
    {
        if (coalesce == 0)
        { /* polling: look at every ring, all the time */
            for (int ch = 1; ch <= NUM_RAMPS; ch++)
                drain(ch);
            if (now_us() - t0 > 10e6)
            {
                printf("timeout\n");
                break;
            }
            continue;
        }
        /* interrupts: sleep until one or more channels interrupt */
        int ready = poll(pfd, NUM_RAMPS, 1000);

        if (ready <= 0)
        {
            printf("%s\n", ready == 0 ? "timeout: no interrupt in 1 s" : "poll failed");
            break;
        }
        wakeups++;
        for (int ch = 1; ch <= NUM_RAMPS; ch++)
        {
            int fd = pfd[ch - 1].fd;
            uint32_t sr;

            if (fd < 0 || !(pfd[ch - 1].revents & POLLIN))
                continue;
            uio_irq_wait(fd); /* returns at once: poll() said it is there */
            chs[ch].irqs++;
            /* clear the source BEFORE walking the ring, so no packet is left behind */
            sr = reg_read(mcdma, S2MM_CH_REG(ch, MCDMA_SR));
            reg_write(mcdma, S2MM_CH_REG(ch, MCDMA_SR), sr & MCDMA_SR_IRQ_MASK);
            if (sr & MCDMA_SR_ERR_IRQ)
                errors++;
            drain(ch);
            uio_irq_enable(fd);
            if (chs[ch].pkts == run_pkts)
            {
                close(fd);
                pfd[ch - 1].fd = -1; /* poll() skips negative descriptors */
            }
        }
    }
    cpu = cpu_us() - cpu0;
    getrusage(RUSAGE_SELF, &ru1);
    reg_write(gpio, GPIO_DATA, CTRL_WORD(0, period));
    if (running > 0)
        t_end = now_us() - t0;
    usleep(5000); /* each ramp ends its packet: it lands in a free descriptor */

    /* 5. Results */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        chan_t *c = &chs[ch];

        printf("ch%d: %d/%d packets, done at %.0f us, %d interrupts (up to %d packets each), bad %d, "
               "TUSER jumps %d, gaps %d, last sample %u, ramp overflow %u\n",
               ch, c->pkts, run_pkts, c->t_done, c->irqs, c->most, c->bad, c->tuser_jumps, c->gaps,
               c->next_sample - 1, overflow_of(ch));
        if (c->pkts != run_pkts || c->bad || c->tuser_jumps || c->gaps || c->next_sample != (uint32_t)run_pkts * PKT_WORDS)
            failed++;
    }
    dropped_total = reg_read(mcdma, S2MM_REG(MCDMA_CPKTDROP));
    printf("total: %d packets, %.0f bytes in %.0f us = %.0f MB/s, dropped by S2MM %u, error interrupts %d\n",
           NUM_RAMPS * run_pkts, (double)NUM_RAMPS * run_pkts * PKT_WORDS * 4, t_end,
           (double)NUM_RAMPS * run_pkts * PKT_WORDS * 4 / t_end, dropped_total, errors);
    printf("CPU: %.0f us of %.0f us (%.1f %%), %d wake-ups from poll(), %ld voluntary context switches\n",
           cpu, t_end, 100.0 * cpu / t_end, wakeups, ru1.ru_nvcsw - ru0.ru_nvcsw);
    mcdma_s2mm_print_regs(mcdma, NUM_RAMPS);

    /* 6. Full mode: every sample, now that the run is over */
    if (full)
    {
        double tc = now_us();

        printf("full check: every sample of the %d packets of each channel\n", run_pkts);
        for (int ch = 1; ch <= NUM_RAMPS; ch++)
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

    for (int ch = 1; ch <= NUM_RAMPS; ch++)
        if (pfd[ch - 1].fd >= 0)
            close(pfd[ch - 1].fd);
    dmamem_close(&mem);
    if (failed || dropped_total || errors)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
