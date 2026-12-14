/*
 * AXI MCDMA, iteration 2 - Stage 1: one PL ramp into S2MM channel 1 (polling)
 *
 * axis_ramp (CHANNEL 1) -> packet FIFO -> AXIS switch -> MCDMA S2MM ch1 -> DDR
 * The ramp is a fake ADC: one 32-bit sample every RAMP_PERIOD clock cycles
 * (10 ns each), packets of PKT_WORDS samples. Word = 0x1 << 28 | sample number,
 * TUSER = packet number, TID = 1, TDEST = 0.
 * The PS arms NUM_PKTS receive descriptors, enables the ramp through the
 * AXI GPIO, waits for the packets and checks that no sample is missing.
 */

#include "xparameters.h"
#include "xmcdma.h"
#include "xmcdma_hw.h"
#include "xgpio.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xstatus.h"
#include "xtime_l.h"

/* ---------------------------------------------------------------------- */
/* Memory map (DDR: 0x0010_0000 .. 0x1FFF_FFFF, program at the start)      */
/* ---------------------------------------------------------------------- */
#define RX_BD_SPACE_BASE 0x10010000U /* RX descriptors (S2MM)       */
#define RX_BUFFER_BASE 0x12000000U   /* received data               */

#define NUM_RAMPS 4 /* ramps = S2MM channels 1..4  */
#define RAMP_MASK ((1U << NUM_RAMPS) - 1)
#define BDS_PER_CHAN 16 /* descriptors in the chain    */
#define NUM_PKTS 8      /* packets to receive          */
#define PKT_WORDS 512   /* = generic PKT_WORDS in HW   */
#define PKT_BYTES (PKT_WORDS * 4)
#define TOTAL_BYTES (NUM_PKTS * PKT_BYTES)

#define BD_CHAN_STRIDE 0x1000U
#define BUF_CHAN_STRIDE 0x100000U
#define RX_BD_BASE(ch) (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BUF_BASE(ch) (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT 10000000U

/* ---------------------------------------------------------------------- */
/* Ramp control through the AXI GPIO (see docs/05_rampas_pl.md)            */
/*   GPIO channel 1 (out): [3:0] enable per ramp, [31:16] period (cycles)  */
/*   GPIO channel 2 (in):  overflow counter of ramp n in [8n-1 : 8n-8]     */
/* ---------------------------------------------------------------------- */
#define RAMP_PERIOD 4 /* 100 x 10 ns = 1 Msample/s   */
#define GPIO_CTRL 1
#define GPIO_STATUS 2
#define CTRL_WORD(en, per) ((((u32)(per) & 0xFFFFU) << 16) | ((u32)(en) & 0xFU))

static XMcdma Mcdma;
static XGpio Gpio;

static int setup_rx(XMcdma *dma, int ch);
static int wait_all(XMcdma *dma, int expected);
static int report_rx(int ch, int expected);
static int check_data(int ch);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_order(void);
static void print_regs(XMcdma *dma);

static XTime TDone[NUM_RAMPS + 1]; /* when channel ch got its last packet */

int main(void)
{
    XMcdma_Config *cfg;
    XTime t0, t_snap, t_last;
    u32 ovf[NUM_RAMPS + 1];
    u32 drops[NUM_RAMPS + 1];
    u32 us, expected_us;
    int status;
    int bad = 0;
    int ch;

    xil_printf("\r\n=== Iteration 2, stage 2: %d PL ramps -> S2MM ch1..%d (polling) ===\r\n",
               NUM_RAMPS, NUM_RAMPS);

    /* 1. MCDMA driver (it also resets the MCDMA) */
    cfg = XMcdma_LookupConfig(XPAR_MCDMA_0_DEVICE_ID);
    if (cfg == NULL)
    {
        xil_printf("ERROR: no config for MCDMA %d\r\n", XPAR_MCDMA_0_DEVICE_ID);
        return XST_FAILURE;
    }
    status = XMcDma_CfgInitialize(&Mcdma, cfg);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: CfgInitialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    xil_printf("MCDMA at 0x%08x: MM2S %s, S2MM %s with %d channels\r\n",
               (u32)cfg->BaseAddress,
               cfg->HasMM2S ? "yes" : "no", cfg->HasS2MM ? "yes" : "no",
               cfg->RxNumChannels);
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS)
    {
        xil_printf("ERROR: this is not the mcdma_ramp hardware\r\n");
        return XST_FAILURE;
    }

    /* 2. AXI GPIO: ramps stopped (it is also the reset value) */
    status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: XGpio_Initialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    xil_printf("GPIO at 0x%08x: ctrl 0x%08x, overflow counters 0x%08x\r\n",
               (u32)XPAR_GPIO_0_BASEADDR,
               XGpio_DiscreteRead(&Gpio, GPIO_CTRL),
               XGpio_DiscreteRead(&Gpio, GPIO_STATUS));

    /* 3. RX of the four channels BEFORE the ramps */
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
    }

    /* 4. Start the four ramps with one write: they start on the same cycle */
    XTime_GetTime(&t0);
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(RAMP_MASK, RAMP_PERIOD));

    /* 5. Poll the four channels until each one has NUM_PKTS packets */
    status = wait_all(&Mcdma, NUM_PKTS);

    /* 6. Read the counters and stop the ramps BEFORE printing anything:
          one UART line takes ~6 ms, and meanwhile the ramps would keep
          sending packets to channels with no descriptors left */
    XTime_GetTime(&t_snap);
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        ovf[ch] = ramp_overflow(ch);
        drops[ch] = pkt_drops(&Mcdma, ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    if (status != XST_SUCCESS)
    {
        print_regs(&Mcdma);
        return XST_FAILURE;
    }

    /* 7. Descriptors of each channel, and in which order they arrived */
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (report_rx(ch, NUM_PKTS) != XST_SUCCESS)
        {
            bad++;
        }
    }
    print_order();

    /* 8. Times and counters */
    t_last = t0;
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        xil_printf("ch%d: last packet at %d us, ramp overflow %d, packets dropped %d\r\n",
                   ch, (int)((TDone[ch] - t0) / (COUNTS_PER_SECOND / 1000000U)),
                   (int)ovf[ch], (int)drops[ch]);
        if (TDone[ch] > t_last)
        {
            t_last = TDone[ch];
        }
    }
    xil_printf("counters read at %d us, then the ramps were stopped\r\n",
               (int)((t_snap - t0) / (COUNTS_PER_SECOND / 1000000U)));

    us = (u32)((t_last - t0) / (COUNTS_PER_SECOND / 1000000U));
    expected_us = (u32)((u64)NUM_PKTS * PKT_WORDS * RAMP_PERIOD / 100U);
    xil_printf("%d packets (%d KB) in %d us (ramps alone: %d us at %d ns per sample): %d MB/s\r\n",
               NUM_RAMPS * NUM_PKTS, NUM_RAMPS * TOTAL_BYTES / 1024, us, expected_us,
               RAMP_PERIOD * 10, us ? (int)(NUM_RAMPS * TOTAL_BYTES / us) : 0);

    print_regs(&Mcdma);

    /* 9. Data of each channel: its own ramp, continuous */
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (check_data(ch) != XST_SUCCESS)
        {
            bad++;
        }
    }

    if (bad)
    {
        xil_printf("FAIL: %d checks failed\r\n", bad);
        return XST_FAILURE;
    }
    xil_printf("PASS: %d ramps x %d packets of %d bytes, each in its channel, no sample lost\r\n",
               NUM_RAMPS, NUM_PKTS, PKT_BYTES);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* RX (S2MM) channel ch: one descriptor per packet buffer                 */
/* ---------------------------------------------------------------------- */
static int setup_rx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaRxChan(dma, ch);
    UINTPTR buf = RX_BUF_BASE(ch);
    u32 *rx = (u32 *)RX_BUF_BASE(ch);
    int status;
    int i;

    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Fill with a marker the ramp never produces, and push it to DDR */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        rx[i] = 0xDEADBEEFU;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    for (i = 0; i < NUM_PKTS; i++)
    {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS)
        {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    xil_printf("RX ch%d: BDs at 0x%08x, buffers at 0x%08x, %d armed\r\n",
               ch, RX_BD_BASE(ch), RX_BUF_BASE(ch), NUM_PKTS);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Poll the four RX channels in turn until each one has 'expected'         */
/* completed descriptors. Only store status, sideband and arrival order    */
/* here: printing waits until the end.                                     */
/* ---------------------------------------------------------------------- */
static u32 RxSts[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxSb[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxLen[NUM_RAMPS + 1][NUM_PKTS];
static int RxDone[NUM_RAMPS + 1];
static u8 Order[NUM_RAMPS * NUM_PKTS]; /* channel of each packet, in arrival order */
static int NumOrder;

static int wait_all(XMcdma *dma, int expected)
{
    XMcdma_ChanCtrl *chan;
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    u32 timeout = POLL_TIMEOUT;
    int pending = NUM_RAMPS;
    int got;
    int ch;
    int n;
    int i;

    while (pending > 0)
    {
        got = 0;
        for (ch = 1; ch <= NUM_RAMPS; ch++)
        {
            if (RxDone[ch] >= expected)
            {
                continue;
            }
            chan = XMcdma_GetMcdmaRxChan(dma, ch);
            n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);
            if (n <= 0)
            {
                continue;
            }

            bd = bd_first;
            for (i = 0; i < n; i++)
            {
                int k = RxDone[ch] + i;

                if (k < expected)
                {
                    RxSts[ch][k] = XMcDma_BdGetSts(bd);
                    RxSb[ch][k] = XMcDma_GetBdSbandStats(bd);
                    RxLen[ch][k] = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
                    Order[NumOrder++] = (u8)ch;
                }
                bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
            }

            if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS)
            {
                xil_printf("RX ch%d: BdChainFree failed\r\n", ch);
                return XST_FAILURE;
            }
            RxDone[ch] += n;
            if (RxDone[ch] >= expected)
            {
                XTime_GetTime(&TDone[ch]);
                pending--;
            }
            got = 1;
        }

        if (!got && --timeout == 0)
        {
            xil_printf("TIMEOUT:");
            for (ch = 1; ch <= NUM_RAMPS; ch++)
            {
                xil_printf(" ch%d %d/%d", ch, RxDone[ch], expected);
            }
            xil_printf("\r\n");
            return XST_FAILURE;
        }
    }
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Print and check the descriptors of channel ch: one whole packet per     */
/* descriptor, from ramp ch, numbered 0, 1, 2...                           */
/* ---------------------------------------------------------------------- */
static int report_rx(int ch, int expected)
{
    int bad = 0;
    int i;

    for (i = 0; i < expected; i++)
    {
        u32 sts = RxSts[ch][i];
        u32 tid = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
        u32 tdest = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
        u32 tuser = RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

        xil_printf("RX ch%d BD %d: %d bytes, status 0x%08x, TID %d TDEST %d TUSER %d\r\n",
                   ch, i, RxLen[ch][i], sts & XMCDMA_BD_STS_ALL_MASK, tid, tdest, tuser);

        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK) ||
            RxLen[ch][i] != PKT_BYTES ||
            tid != (u32)ch || tdest != (u32)(ch - 1) || tuser != (u32)i)
        {
            bad++;
        }
    }

    xil_printf("RX ch%d: %d/%d descriptors completed, %d wrong\r\n",
               ch, expected, expected, bad);
    return bad ? XST_FAILURE : XST_SUCCESS;
}

static void print_order(void)
{
    int i;

    xil_printf("arrival order:");
    for (i = 0; i < NumOrder; i++)
    {
        xil_printf(" %d", Order[i]);
    }
    xil_printf("\r\n");
}

/* ---------------------------------------------------------------------- */
/* The ramp must be continuous: word k = channel << 28 | k                 */
/* ---------------------------------------------------------------------- */
static int check_data(int ch)
{
    u32 *rx = (u32 *)RX_BUF_BASE(ch);
    u32 expected = 0;
    int gaps = 0;
    int lost = 0;
    int errors = 0;
    int i;

    /* The DMA wrote DDR behind the CPU's back: discard stale cache lines */
    Xil_DCacheInvalidateRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    xil_printf("ch%d first words: 0x%08x 0x%08x 0x%08x ... last 0x%08x\r\n",
               ch, rx[0], rx[1], rx[2], rx[NUM_PKTS * PKT_WORDS - 1]);

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        u32 w = rx[i];
        u32 sample = w & 0x0FFFFFFFU;

        if ((w >> 28) != (u32)ch)
        {
            /* Not a sample of this ramp (e.g. 0xDEADBEEF: never written) */
            if (errors < 10)
            {
                xil_printf("  word %d: 0x%08x is not from ramp %d\r\n", i, w, ch);
            }
            errors++;
            continue;
        }
        if (sample != expected)
        {
            /* Samples lost before this word: the ramp jumped */
            if (gaps < 10)
            {
                xil_printf("  word %d: sample %d, expected %d (%d lost)\r\n",
                           i, sample, expected, (int)(sample - expected));
            }
            gaps++;
            lost += (int)(sample - expected);
        }
        expected = sample + 1;
    }

    xil_printf("check_data ch%d: %d words, %d foreign, %d gaps, %d samples lost\r\n",
               ch, NUM_PKTS * PKT_WORDS, errors, gaps, lost);
    return (errors == 0 && gaps == 0) ? XST_SUCCESS : XST_FAILURE;
}

static u32 ramp_overflow(int ch)
{
    return (XGpio_DiscreteRead(&Gpio, GPIO_STATUS) >> (8 * (ch - 1))) & 0xFFU;
}

/* Packets the S2MM dropped in channel ch because it had no descriptors */
static u32 pkt_drops(XMcdma *dma, int ch)
{
    UINTPTR rx = dma->Config.BaseAddress + XMCDMA_RX_OFFSET;

    return XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + (ch - 1) * XMCDMA_NXTCHAN_OFFSET);
}

/* ---------------------------------------------------------------------- */
/* S2MM common registers and channel registers                            */
/* ---------------------------------------------------------------------- */
static void print_regs(XMcdma *dma)
{
    UINTPTR rx = dma->Config.BaseAddress + XMCDMA_RX_OFFSET;
    int ch;

    xil_printf("S2MM: CCR 0x%08x CSR 0x%08x CHEN 0x%08x ERR 0x%08x, dropped %d\r\n",
               XMcdma_ReadReg(rx, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CHEN_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_ERR_OFFSET),
               (int)XMcdma_ReadReg(rx, XMCDMA_CPKTDROP_OFFSET));
    for (ch = 1; ch <= 4; ch++)
    {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: S2MM CR 0x%08x SR 0x%08x, dropped %d\r\n", ch,
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off),
                   (int)XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + off));
    }
}