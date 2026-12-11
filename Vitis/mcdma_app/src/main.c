/*
 * AXI MCDMA - Stage 3: four channels, one interrupt per channel
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * Same transfer as stage 2, but the CPU no longer polls: each channel
 * and direction has its own interrupt line (GIC 61..64 TX, 65..68 RX).
 * With coalescing, a channel interrupts once every COALESCE_COUNT
 * packets; its handler collects the completed descriptors.
 */

#include "xparameters.h"
#include "xmcdma.h"
#include "xmcdma_hw.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xstatus.h"
#include "xscugic.h"
#include "xil_exception.h"

/* ---------------------------------------------------------------------- */
/* Memory map (DDR: 0x0010_0000 .. 0x1FFF_FFFF, program at the start)      */
/* ---------------------------------------------------------------------- */
#define TX_BD_SPACE_BASE 0x10000000U /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE 0x10010000U /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE 0x11000000U   /* data to send                */
#define RX_BUFFER_BASE 0x12000000U   /* received data               */

#define NUM_CHANS 4     /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN 16 /* descriptors per channel     */
#define NUM_PKTS 8      /* packets per channel         */
#define PKT_BYTES 1024
#define PKT_WORDS (PKT_BYTES / 4)
#define TOTAL_BYTES (NUM_PKTS * PKT_BYTES) /* per channel      */

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE 0x1000U   /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE 0x10000U /* 8 KB used per channel       */
#define TX_BD_BASE(ch) (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch) (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch) (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch) (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT 10000000U

static XMcdma Mcdma;

static int setup_rx(XMcdma *dma, int ch);
static int setup_tx_and_send(XMcdma *dma, int ch);
static int check_data(int ch);
static void print_regs(XMcdma *dma);

/* ---------------------------------------------------------------------- */
/* Stage 3: one interrupt line per channel and direction                  */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID XPAR_SCUGIC_SINGLE_DEVICE_ID

/* GIC IDs from xparameters.h: index = channel (entry 0 unused) */
static const u16 TxIrqId[NUM_CHANS + 1] = {0,
                                           XPAR_FABRIC_MCDMA_0_MM2S_CH1_INTROUT_VEC_ID,  /* 61 */
                                           XPAR_FABRIC_MCDMA_0_MM2S_CH2_INTROUT_VEC_ID,  /* 62 */
                                           XPAR_FABRIC_MCDMA_0_MM2S_CH3_INTROUT_VEC_ID,  /* 63 */
                                           XPAR_FABRIC_MCDMA_0_MM2S_CH4_INTROUT_VEC_ID}; /* 64 */
static const u16 RxIrqId[NUM_CHANS + 1] = {0,
                                           XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID,  /* 65 */
                                           XPAR_FABRIC_MCDMA_0_S2MM_CH2_INTROUT_VEC_ID,  /* 66 */
                                           XPAR_FABRIC_MCDMA_0_S2MM_CH3_INTROUT_VEC_ID,  /* 67 */
                                           XPAR_FABRIC_MCDMA_0_S2MM_CH4_INTROUT_VEC_ID}; /* 68 */

/* Interrupt coalescing per channel: one interrupt every COALESCE_COUNT
   completed PACKETS (descriptors with EOF), 1..255 */
#define COALESCE_COUNT 4
/* Delay timer (1..255, the driver does not accept 0). Its interrupt
   stays disabled; see the experiment in the guide. */
#define COALESCE_DELAY 255

static XScuGic Intc;

/* Shared between the handlers and main(): must be volatile.
   Index = channel number (entry 0 unused). */
static volatile int tx_done[NUM_CHANS + 1];
static volatile int rx_done[NUM_CHANS + 1];
static volatile int tx_irqs[NUM_CHANS + 1];
static volatile int rx_irqs[NUM_CHANS + 1];
static volatile int rx_bad_sb[NUM_CHANS + 1];
static volatile int dma_error = 0;

static int setup_intr(XMcdma *dma);
static int chan_irq_enable(XMcdma_ChanCtrl *chan);
static void chan_done(void *ref);
static void chan_error(void *ref, u32 mask);
static int all_done(void);

int main(void)
{
    XMcdma_Config *cfg;
    u32 timeout = POLL_TIMEOUT;
    int status;
    int ch;
    int failed = 0;

    xil_printf("\r\n=== AXI MCDMA loopback, %d channels (interrupts) ===\r\n",
               NUM_CHANS);

    /* 1. Initialize the driver (it also resets the MCDMA) */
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
    xil_printf("MCDMA at 0x%08x: %d TX channels, %d RX channels, "
               "length width %d bits\r\n",
               (u32)cfg->BaseAddress, cfg->TxNumChannels,
               cfg->RxNumChannels, (int)cfg->MaxTransferlen);
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS)
    {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }

    /* 2. Interrupt controller BEFORE starting any channel */
    status = setup_intr(&Mcdma);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: setup_intr failed\r\n");
        return XST_FAILURE;
    }

    /* 3. RX first (all channels), then TX: same as stage 2 */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS)
        {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS)
        {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. The CPU is free now: the handlers count the completed descriptors */
    while (!all_done() && !dma_error)
    {
        if (--timeout == 0)
        {
            xil_printf("TIMEOUT:\r\n");
            for (ch = 1; ch <= NUM_CHANS; ch++)
            {
                xil_printf("  ch%d: TX %d/%d (%d IRQs), RX %d/%d (%d IRQs)\r\n",
                           ch, tx_done[ch], NUM_PKTS, tx_irqs[ch],
                           rx_done[ch], NUM_PKTS, rx_irqs[ch]);
            }
            return XST_FAILURE;
        }
    }
    if (dma_error)
    {
        xil_printf("ERROR: a channel reported an error\r\n");
        return XST_FAILURE;
    }

    /* 5. What each channel did */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        xil_printf("ch%d: TX %d BDs in %d IRQs | RX %d BDs in %d IRQs | "
                   "wrong TID/TDEST %d\r\n",
                   ch, tx_done[ch], tx_irqs[ch], rx_done[ch], rx_irqs[ch],
                   rx_bad_sb[ch]);
        if (rx_bad_sb[ch])
        {
            failed++;
        }
    }

    /* 6. Registers: CR now has IOC/Err enabled and the coalescing value */
    print_regs(&Mcdma);

    /* 7. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (check_data(ch) != XST_SUCCESS)
        {
            failed++;
        }
    }
    if (failed)
    {
        xil_printf("FAIL: %d problem(s) found\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d channels x %d packets of %d bytes, by interrupts\r\n",
               NUM_CHANS, NUM_PKTS, PKT_BYTES);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* RX (S2MM) channel ch: one descriptor per receive buffer                */
/* ---------------------------------------------------------------------- */
static int setup_rx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaRxChan(dma, ch);
    UINTPTR buf = RX_BUF_BASE(ch);
    u32 *rx = (u32 *)RX_BUF_BASE(ch);
    int status;
    int i;

    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS)
    {
        return XST_FAILURE;
    }

    /* This channel's own chain of BDS_PER_CHAN descriptors */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    /* One descriptor per buffer */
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

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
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
/* TX (MM2S) channel ch: one descriptor per packet, with SOF and EOF      */
/* ---------------------------------------------------------------------- */
static int setup_tx_and_send(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaTxChan(dma, ch);
    XMcdma_Bd *bd;
    UINTPTR buf = TX_BUF_BASE(ch);
    u32 *tx = (u32 *)TX_BUF_BASE(ch);
    int status;
    int p, w;

    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS)
    {
        return XST_FAILURE;
    }

    status = XMcDma_ChanBdCreate(chan, TX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS)
    {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW.
       A packet that lands on the wrong RX channel shows the wrong CC. */
    for (p = 0; p < NUM_PKTS; p++)
    {
        for (w = 0; w < PKT_WORDS; w++)
        {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++)
    {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS)
        {
            xil_printf("TX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }

        /* 1 packet = 1 descriptor: SOF + EOF */
        XMcDma_BdSetCtrl(bd, XMCDMA_BD_CTRL_SOF_MASK | XMCDMA_BD_CTRL_EOF_MASK);

        /* Sideband: TID = channel, TUSER = packet number */
        XMcDma_BdSetCtrlSideBand(bd, ch, p);

        Xil_DCacheFlushRange((UINTPTR)bd, XMCDMA_BD_MINIMUM_ALIGNMENT);

        buf += PKT_BYTES;
    }

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS)
    {
        xil_printf("TX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    xil_printf("TX ch%d: BDs at 0x%08x, buffers at 0x%08x, %d sent\r\n",
               ch, TX_BD_BASE(ch), TX_BUF_BASE(ch), NUM_PKTS);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* GIC: connect the 8 MCDMA lines, one per channel and direction          */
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

    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        XMcdma_ChanCtrl *tx = XMcdma_GetMcdmaTxChan(dma, ch);
        XMcdma_ChanCtrl *rx = XMcdma_GetMcdmaRxChan(dma, ch);

        /* Priority 0xA0, active-high LEVEL (0x1): the introut lines are
           level interrupts (LEVEL_HIGH in the .hwh). The line stays high
           until the handler acknowledges the channel's SR. */
        XScuGic_SetPriorityTriggerType(&Intc, TxIrqId[ch], 0xA0, 0x1);
        XScuGic_SetPriorityTriggerType(&Intc, RxIrqId[ch], 0xA0, 0x1);

        /* The driver's per-channel handler: it reads and acknowledges the
           channel's SR and calls our chan_done()/chan_error(). The channel
           pointer is its argument, so each line knows its channel. */
        status = XScuGic_Connect(&Intc, TxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler, tx);
        if (status != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler, rx);
        if (status != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
        XScuGic_Enable(&Intc, TxIrqId[ch]);
        XScuGic_Enable(&Intc, RxIrqId[ch]);

        xil_printf("GIC: ch%d TX IRQ %d, RX IRQ %d\r\n",
                   ch, TxIrqId[ch], RxIrqId[ch]);
    }

    /* Route the ARM IRQ exception to the GIC driver and enable it */
    Xil_ExceptionInit();
    Xil_ExceptionRegisterHandler(XIL_EXCEPTION_ID_INT,
                                 (Xil_ExceptionHandler)XScuGic_InterruptHandler,
                                 &Intc);
    Xil_ExceptionEnable();

    xil_printf("Coalescing: 1 interrupt every %d packets per channel\r\n",
               COALESCE_COUNT);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Per channel: callbacks, coalescing and which interrupts are enabled    */
/* ---------------------------------------------------------------------- */
static int chan_irq_enable(XMcdma_ChanCtrl *chan)
{
    /* The callback argument is the channel itself */
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_DONE,
                           (void *)chan_done, chan);
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_ERROR,
                           (void *)chan_error, chan);

    /* CR[23:16] = coalescing count, CR[31:24] = delay timer */
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE_COUNT, COALESCE_DELAY) != XST_SUCCESS)
    {
        xil_printf("ch%d: SetChanCoalesceDelay failed\r\n", (int)chan->Chan_id);
        return XST_FAILURE;
    }

    /* CR bit 5 (IOC) and bit 7 (Err). Bit 6 (delay timer) stays off. */
    XMcdma_IntrEnable(chan, XMCDMA_IRQ_IOC_MASK | XMCDMA_IRQ_ERROR_MASK);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Done handler (interrupt context): collect the completed descriptors    */
/* ---------------------------------------------------------------------- */
static void chan_done(void *ref)
{
    XMcdma_ChanCtrl *chan = (XMcdma_ChanCtrl *)ref;
    int id = chan->Chan_id;
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    int n;
    int i;

    n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

    bd = bd_first;
    for (i = 0; i < n; i++)
    {
        u32 sts;

        if (chan->IsRxChan)
        {
            u32 sb = XMcDma_GetBdSbandStats(bd);
            u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
            u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;

            sts = XMcDma_BdGetSts(bd);
            if (tid != (u32)id || tdest != (u32)(id - 1))
            {
                rx_bad_sb[id]++;
            }
        }
        else
        {
            sts = XMcDma_TxBdGetSts(bd);
        }
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK))
        {
            dma_error = 1;
        }
        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0)
    {
        XMcdma_BdChainFree(chan, n, bd_first);
    }

    /* No xil_printf here: the UART is slow, keep the handler short */
    if (chan->IsRxChan)
    {
        rx_done[id] += (n > 0) ? n : 0;
        rx_irqs[id]++;
    }
    else
    {
        tx_done[id] += (n > 0) ? n : 0;
        tx_irqs[id]++;
    }
}

/* ---------------------------------------------------------------------- */
/* Error handler (interrupt context)                                      */
/* ---------------------------------------------------------------------- */
static void chan_error(void *ref, u32 mask)
{
    (void)ref;
    (void)mask;
    dma_error = 1;
}

/* ---------------------------------------------------------------------- */
/* Have all channels completed all their descriptors?                     */
/* ---------------------------------------------------------------------- */
static int all_done(void)
{
    int ch;

    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (tx_done[ch] < NUM_PKTS || rx_done[ch] < NUM_PKTS)
        {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Common and per-channel registers (offsets in docs/00_teoria_mcdma.md)  */
/* ---------------------------------------------------------------------- */
static void print_regs(XMcdma *dma)
{
    UINTPTR tx = dma->Config.BaseAddress;
    UINTPTR rx = tx + XMCDMA_RX_OFFSET;
    int ch;

    xil_printf("MM2S: CCR 0x%08x CSR 0x%08x CHEN 0x%08x\r\n",
               XMcdma_ReadReg(tx, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(tx, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(tx, XMCDMA_CHEN_OFFSET));
    xil_printf("S2MM: CCR 0x%08x CSR 0x%08x CHEN 0x%08x\r\n",
               XMcdma_ReadReg(rx, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CHEN_OFFSET));

    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: MM2S CR 0x%08x SR 0x%08x | S2MM CR 0x%08x SR 0x%08x\r\n",
                   ch,
                   XMcdma_ReadReg(tx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(tx, XMCDMA_SR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off));
    }
}

/* ---------------------------------------------------------------------- */
/* Compare RX against TX for channel ch                                   */
/* ---------------------------------------------------------------------- */
static int check_data(int ch)
{
    u32 *tx = (u32 *)TX_BUF_BASE(ch);
    u32 *rx = (u32 *)RX_BUF_BASE(ch);
    int errors = 0;
    int i;

    /* The DMA wrote DDR behind the CPU's back: discard stale cache lines */
    Xil_DCacheInvalidateRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        if (rx[i] != tx[i])
        {
            if (errors < 10)
            {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}