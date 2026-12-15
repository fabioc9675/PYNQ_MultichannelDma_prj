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
#include "xscugic.h"
#include "xil_exception.h"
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
#define RING_BDS 32   /* descriptors (and buffers) per channel */
#define COALESCE 8    /* one interrupt every 8 packets */
#define RUN_PKTS 2000 /* packets per channel (multiple of COALESCE) */
#define PKT_WORDS 512 /* = generic PKT_WORDS in HW   */
#define PKT_BYTES (PKT_WORDS * 4)

#define BD_CHAN_STRIDE 0x1000U
#define BUF_CHAN_STRIDE 0x100000U
#define RX_BD_BASE(ch) (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BUF_BASE(ch) (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define RUN_TIMEOUT_US 5000000U /* give up after 5 s           */
#define US(t) ((u32)((t) / (COUNTS_PER_SECOND / 1000000U)))

/* ---------------------------------------------------------------------- */
/* Interrupts: s2mm_ch1..4_introut -> IRQ_F2P[3:0] -> GIC 61..64           */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID XPAR_SCUGIC_SINGLE_DEVICE_ID
static const u32 RxIrqId[NUM_RAMPS + 1] = {
    0,
    XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID,
    XPAR_FABRIC_MCDMA_0_S2MM_CH2_INTROUT_VEC_ID,
    XPAR_FABRIC_MCDMA_0_S2MM_CH3_INTROUT_VEC_ID,
    XPAR_FABRIC_MCDMA_0_S2MM_CH4_INTROUT_VEC_ID,
};

/* ---------------------------------------------------------------------- */
/* Ramp control through the AXI GPIO (see docs/05_rampas_pl.md)            */
/*   GPIO channel 1 (out): [3:0] enable per ramp, [31:16] period (cycles)  */
/*   GPIO channel 2 (in):  overflow counter of ramp n in [8n-1 : 8n-8]     */
/* ---------------------------------------------------------------------- */
#define RAMP_PERIOD 8 /* 4 ramps x 50 MB/s = 200 MB/s */
#define GPIO_CTRL 1
#define GPIO_STATUS 2
#define CTRL_WORD(en, per) ((((u32)(per) & 0xFFFFU) << 16) | ((u32)(en) & 0xFU))

static XMcdma Mcdma;
static XGpio Gpio;
static XScuGic Intc;

static int setup_rx(XMcdma *dma, int ch);
static int setup_intr(XMcdma *dma);
static void rx_done(void *ref);
static void rx_error(void *ref, u32 mask);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_regs(XMcdma *dma);

/* Per channel results, written by the interrupt handler */
static volatile u32 RxPkts[NUM_RAMPS + 1];      /* packets received        */
static volatile u32 RxIrqs[NUM_RAMPS + 1];      /* interrupts              */
static volatile u32 RxBad[NUM_RAMPS + 1];       /* wrong status/length/sideband/channel */
static volatile u32 PktJumps[NUM_RAMPS + 1];    /* packets missing in the TUSER sequence */
static volatile u32 SamplesLost[NUM_RAMPS + 1]; /* gaps in the ramp, between and inside packets */
static volatile u32 IrqTicks[NUM_RAMPS + 1];    /* time spent in the handler */
static volatile int DmaError;
static u16 NextTuser[NUM_RAMPS + 1];  /* expected TUSER of the next packet */
static u32 NextSample[NUM_RAMPS + 1]; /* expected first sample of the next packet */

int main(void)
{
    XMcdma_Config *cfg;
    XTime t0, now, t_end;
    u32 ovf[NUM_RAMPS + 1];
    u32 us, run_us, irq_us;
    int status;
    int ch;
    int done;

    xil_printf("\r\n=== Iteration 2, stage 3: %d PL ramps -> S2MM, continuous (interrupts) ===\r\n",
               NUM_RAMPS);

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
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS)
    {
        xil_printf("ERROR: this is not the mcdma_ramp hardware\r\n");
        return XST_FAILURE;
    }

    /* 2. AXI GPIO: ramps stopped */
    status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: XGpio_Initialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));

    /* 3. GIC, then the rings of the four channels (with their interrupts) */
    if (setup_intr(&Mcdma) != XST_SUCCESS)
    {
        xil_printf("ERROR: interrupt setup failed\r\n");
        return XST_FAILURE;
    }
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
    }
    xil_printf("%d channels x %d descriptors of %d bytes, 1 interrupt every %d packets\r\n",
               NUM_RAMPS, RING_BDS, PKT_BYTES, COALESCE);
    xil_printf("ramps: period %d (%d ns per sample, %d MB/s each, %d MB/s together), %d packets each\r\n",
               RAMP_PERIOD, RAMP_PERIOD * 10, 400 / RAMP_PERIOD,
               NUM_RAMPS * 400 / RAMP_PERIOD, RUN_PKTS);

    /* 4. Start the four ramps and let the interrupts do the work */
    XTime_GetTime(&t0);
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(RAMP_MASK, RAMP_PERIOD));

    do
    {
        XTime_GetTime(&now);
        done = 1;
        for (ch = 1; ch <= NUM_RAMPS; ch++)
        {
            if (RxPkts[ch] < RUN_PKTS)
            {
                done = 0;
            }
        }
    } while (!done && !DmaError && US(now - t0) < RUN_TIMEOUT_US);
    t_end = now;

    /* 5. Overflow counters, then stop the ramps. Wait 1 ms (they finish the
          packet in progress) and turn the interrupts off before printing */
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        ovf[ch] = ramp_overflow(ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    do
    {
        XTime_GetTime(&now);
    } while (US(now - t_end) < 1000U);
    Xil_ExceptionDisable();

    /* 6. Results */
    run_us = US(t_end - t0);
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        irq_us = US(IrqTicks[ch]);
        xil_printf("ch%d: %d packets, %d IRQs, %d bad, %d packets missing (TUSER), "
                   "%d samples lost, ramp overflow %d, S2MM dropped %d, handler %d us\r\n",
                   ch, (int)RxPkts[ch], (int)RxIrqs[ch], (int)RxBad[ch], (int)PktJumps[ch],
                   (int)SamplesLost[ch], (int)ovf[ch], (int)pkt_drops(&Mcdma, ch), (int)irq_us);
    }
    us = (u32)((u64)RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100U);
    xil_printf("%d x %d packets (%d KB) in %d us (ramps alone: %d us): %d MB/s\r\n",
               NUM_RAMPS, RUN_PKTS, NUM_RAMPS * RUN_PKTS * PKT_BYTES / 1024, (int)run_us,
               (int)us, run_us ? (int)((u64)NUM_RAMPS * RUN_PKTS * PKT_BYTES / run_us) : 0);
    irq_us = 0;
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        irq_us += US(IrqTicks[ch]);
    }
    xil_printf("CPU in the handlers: %d us = %d.%d %% of the run\r\n", (int)irq_us,
               run_us ? (int)(irq_us * 100U / run_us) : 0,
               run_us ? (int)((irq_us * 1000U / run_us) % 10U) : 0);

    print_regs(&Mcdma);

    status = (done && !DmaError) ? XST_SUCCESS : XST_FAILURE;
    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (RxBad[ch] || PktJumps[ch] || SamplesLost[ch] || pkt_drops(&Mcdma, ch))
        {
            status = XST_FAILURE;
        }
    }
    if (!done)
    {
        xil_printf("TIMEOUT after %d us\r\n", (int)run_us);
    }
    if (DmaError)
    {
        xil_printf("DMA error interrupt\r\n");
    }
    if (status != XST_SUCCESS)
    {
        xil_printf("FAIL\r\n");
        return XST_FAILURE;
    }
    xil_printf("PASS: %d ramps streamed %d packets each, nothing lost\r\n", NUM_RAMPS, RUN_PKTS);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* RX (S2MM) channel ch: one descriptor per packet buffer                 */
/* ---------------------------------------------------------------------- */
static int setup_rx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaRxChan(dma, ch);
    UINTPTR buf = RX_BUF_BASE(ch);
    int status;
    int i;

    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

    /* ChanBdCreate links the last descriptor back to the first: a ring */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), RING_BDS);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    for (i = 0; i < RING_BDS; i++)
    {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS)
        {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Handlers, coalescing and IRQ enables. The driver refuses a delay of 0;
       with 0xFF the delay timer runs, but its interrupt (CR bit 6) stays off */
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_DONE, (void *)rx_done, chan);
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_ERROR, (void *)rx_error, chan);
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE, 0xFF) != XST_SUCCESS)
    {
        xil_printf("RX ch%d SetChanCoalesceDelay failed\r\n", ch);
        return XST_FAILURE;
    }
    XMcdma_IntrEnable(chan, XMCDMA_IRQ_IOC_MASK | XMCDMA_IRQ_ERROR_MASK);

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* GIC: one line per S2MM channel, level-sensitive, handled by the driver */
/* ---------------------------------------------------------------------- */
static int setup_intr(XMcdma *dma)
{
    XScuGic_Config *cfg;
    int status;
    int ch;

    cfg = XScuGic_LookupConfig(INTC_DEVICE_ID);
    if (cfg == NULL)
    {
        return XST_FAILURE;
    }
    status = XScuGic_CfgInitialize(&Intc, cfg, cfg->CpuBaseAddress);
    if (status != XST_SUCCESS)
    {
        return XST_FAILURE;
    }

    for (ch = 1; ch <= NUM_RAMPS; ch++)
    {
        XScuGic_SetPriorityTriggerType(&Intc, RxIrqId[ch], 0xA0, 0x1);
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler,
                                 XMcdma_GetMcdmaRxChan(dma, ch));
        if (status != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
        XScuGic_Enable(&Intc, RxIrqId[ch]);
    }

    Xil_ExceptionInit();
    Xil_ExceptionRegisterHandler(XIL_EXCEPTION_ID_INT,
                                 (Xil_ExceptionHandler)XScuGic_InterruptHandler, &Intc);
    Xil_ExceptionEnable();
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Done handler (interrupt context): check each completed packet and give  */
/* its descriptor back at once. Only the first and the last word of each   */
/* buffer are read: if the ramp skipped samples anywhere, last - first is  */
/* more than PKT_WORDS - 1.                                                */
/* ---------------------------------------------------------------------- */
static void rx_done(void *ref)
{
    XMcdma_ChanCtrl *chan = (XMcdma_ChanCtrl *)ref;
    int ch = chan->Chan_id;
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    UINTPTR bufs[RING_BDS];
    XTime t_in, t_out;
    int n;
    int i;

    XTime_GetTime(&t_in);
    RxIrqs[ch]++;

    n = XMcdma_BdChainFromHW(chan, RING_BDS, &bd_first);
    bd = bd_first;
    for (i = 0; i < n; i++)
    {
        u32 sts = XMcDma_BdGetSts(bd);
        u32 sb = XMcDma_GetBdSbandStats(bd);
        u32 len = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
        u16 tuser = (u16)(sb & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK);
        UINTPTR buf = (UINTPTR)XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
        u32 *w = (u32 *)buf;
        u32 first, last;

        bufs[i] = buf;

        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) || !(sts & XMCDMA_BD_STS_COMPLETE_MASK) ||
            len != PKT_BYTES ||
            ((sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24) != (u32)ch ||
            ((sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16) != (u32)(ch - 1))
        {
            RxBad[ch]++;
        }

        /* Whole packets that never arrived: a jump in TUSER */
        if (tuser != NextTuser[ch])
        {
            PktJumps[ch] += (u16)(tuser - NextTuser[ch]);
        }
        NextTuser[ch] = tuser + 1;

        /* Only the cache lines of the first and the last word */
        Xil_DCacheInvalidateRange(buf, 32);
        Xil_DCacheInvalidateRange(buf + PKT_BYTES - 32, 32);
        first = w[0];
        last = w[PKT_WORDS - 1];
        if ((first >> 28) != (u32)ch || (last >> 28) != (u32)ch)
        {
            RxBad[ch]++;
        }
        else
        {
            first &= 0x0FFFFFFFU;
            last &= 0x0FFFFFFFU;
            /* lost before this packet (also whole dropped packets) */
            SamplesLost[ch] += first - NextSample[ch];
            /* lost inside this packet */
            SamplesLost[ch] += last - first - (PKT_WORDS - 1);
            NextSample[ch] = last + 1;
        }

        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0)
    {
        XMcdma_BdChainFree(chan, n, bd_first);

        /* Give the same buffers back, in the same order, and move the tail.
           Not XMcDma_ChanToHw: the driver's interrupt handler has just marked
           the channel idle, and ChanToHw would rewrite CURDESC of a channel
           that is still running. UpdateChanTDesc only moves the tail. */
        for (i = 0; i < n; i++)
        {
            if (XMcDma_ChanSubmit(chan, bufs[i], PKT_BYTES) != XST_SUCCESS)
            {
                DmaError = 1;
            }
        }
        if (XMcdma_UpdateChanTDesc(chan) != XST_SUCCESS)
        {
            DmaError = 1;
        }
        RxPkts[ch] += n;
    }

    XTime_GetTime(&t_out);
    IrqTicks[ch] += (u32)(t_out - t_in);
}

static void rx_error(void *ref, u32 mask)
{
    (void)ref;
    (void)mask;
    DmaError = 1;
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