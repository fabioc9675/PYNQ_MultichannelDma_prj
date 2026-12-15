/*
 * ramp_test.c - Stage 1: ONE PL ramp -> S2MM channel 1, by polling.
 * 8 packets of 512 samples, one descriptor each. Checks status, sideband
 * (TID = channel, TDEST = channel - 1, TUSER = packet number) and that the
 * samples go 0, 1, 2 ... without gaps.
 * Run: sudo ./ramp_test
 */
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include "common.h"
#include "dmamem.h"
#include "mcdma.h"
#include "ramps.h"
#include "uio.h"

#define RAMP_CH 1
#define NUM_PKTS 8
#define PKT_BYTES (RAMP_PKT_WORDS * 4)
#define RAMP_PERIOD 100 /* cycles of 10 ns per sample */

int main(void)
{
    size_t sz;
    regs_t mcdma;
    ramps_t ramps;
    dmamem_t mem;
    s2mm_chan_t rx;
    double t0, t1;
    int done = 0, bad = 0, tuser_wrong = 0, wrong_ch = 0, gaps = 0;
    uint32_t first = 0, prev = 0, dropped;

    printf("=== stage 1: PL ramp -> S2MM ch%d, polling ===\n", RAMP_CH);
    mcdma = uio_map("mcdma", &sz);
    ramps.ctrl_gpio = uio_map("ramp_gpio", &sz);
    ramps.ovf_gpio = uio_map("ovf_gpio", &sz);
    if (mcdma == NULL || ramps.ctrl_gpio == NULL || ramps.ovf_gpio == NULL ||
        dmamem_open(&mem, chan_mem_bytes(NUM_PKTS, PKT_BYTES)))
        return 1;

    /* 1. Ramps stopped, MCDMA reset */
    ramps_set(&ramps, 0, RAMP_PERIOD);
    if (mcdma_s2mm_reset(mcdma))
    {
        printf("MCDMA reset did not finish (is the PL loaded and its clock running?)\n");
        return 1;
    }
    printf("after reset:\n");
    mcdma_s2mm_print_regs(mcdma, 1);

    /* 2. One descriptor per packet; TAILDESC = the last one: the channel stops there */
    if (chan_setup(&rx, &mem, mcdma, RAMP_CH, NUM_PKTS, PKT_BYTES))
        return 1;
    printf("ch%d: %d BDs at 0x%010llX, buffers at 0x%010llX\n", RAMP_CH, NUM_PKTS,
           (unsigned long long)rx.bd_phys, (unsigned long long)rx.buf_phys);
    s2mm_chan_set_irq(&rx, 0);
    s2mm_chan_start(&rx, NUM_PKTS - 1);

    /* 3. Start the ramp, poll the last descriptor, stop the ramp
          (it ends the packet in progress, which is dropped: no BD left) */
    t0 = now_us();
    ramps_set(&ramps, 1u << (RAMP_CH - 1), RAMP_PERIOD);
    while (!(rx.bd[NUM_PKTS - 1].status & BD_STS_CMPLT) && now_us() - t0 < 1e6)
        ;
    t1 = now_us();
    ramps_set(&ramps, 0, RAMP_PERIOD);
    usleep(2000);

    /* 4. Check descriptors, sideband and every sample */
    for (int i = 0; i < NUM_PKTS; i++)
    {
        uint32_t sts = rx.bd[i].status, sb = rx.bd[i].sideband;
        volatile uint32_t *d = s2mm_chan_buf(&rx, i);

        if (sts & BD_STS_CMPLT)
            done++;
        if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) ||
            (sts & BD_STS_LEN) != PKT_BYTES || BD_SB_TID(sb) != RAMP_CH || BD_SB_TDEST(sb) != RAMP_CH - 1)
            bad++;
        if (BD_SB_TUSER(sb) != (uint32_t)i)
            tuser_wrong++;
        for (int k = 0; k < RAMP_PKT_WORDS; k++)
        {
            uint32_t w = d[k], s = RAMP_SAMPLE(w);

            if (RAMP_CHANNEL(w) != RAMP_CH)
                wrong_ch++;
            if (i == 0 && k == 0)
                first = s;
            else if (s != prev + 1)
                gaps++;
            prev = s;
        }
        printf("  BD %d: STATUS 0x%08X %u bytes | TID %u TDEST %u TUSER %u | 0x%08X .. 0x%08X\n",
               i, sts, sts & BD_STS_LEN, BD_SB_TID(sb), BD_SB_TDEST(sb), BD_SB_TUSER(sb), d[0],
               d[RAMP_PKT_WORDS - 1]);
    }
    dropped = s2mm_chan_dropped(&rx); /* read once: it clears */
    printf("ch%d: %d/%d packets in %.0f us (ramp alone %d us), bad %d, TUSER wrong %d, wrong channel %d, "
           "first sample %u, gaps %d, ramp overflow %u, dropped after the last BD %u\n",
           RAMP_CH, done, NUM_PKTS, t1 - t0, NUM_PKTS * RAMP_PKT_WORDS * RAMP_PERIOD / 100, bad,
           tuser_wrong, wrong_ch, first, gaps, ramps_overflow(&ramps, RAMP_CH), dropped);
    mcdma_s2mm_print_regs(mcdma, 1);

    dmamem_close(&mem);
    if (done == NUM_PKTS && !bad && !tuser_wrong && !wrong_ch && first == 0 && !gaps)
    {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
