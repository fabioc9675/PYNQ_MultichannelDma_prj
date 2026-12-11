/*
 * AXI MCDMA - Stage 2: four channels, loopback with polling
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * Every channel sends NUM_PKTS packets of PKT_BYTES (1 packet = 1
 * descriptor) from its own buffers. All of them share one stream: the
 * MCDMA tags each packet with TDEST = channel - 1, and S2MM uses that
 * TDEST to write it with the descriptors of the same RX channel.
 */

#include "xparameters.h"
#include "xmcdma.h"
#include "xmcdma_hw.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xstatus.h"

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
static int wait_done(XMcdma_ChanCtrl *chan, int expected, const char *name);
static int check_data(int ch);
static void print_regs(XMcdma *dma);

int main(void)
{
    XMcdma_Config *cfg;
    int status;
    int ch;
    int failed = 0;

    xil_printf("\r\n=== AXI MCDMA loopback, %d channels (polling) ===\r\n",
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

    /* 2. RX first, ALL channels: a packet whose TDEST points to an RX
          channel that is not ready cannot be written to memory */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS)
        {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 3. TX: each channel starts sending as soon as its ChanToHw runs.
          The MM2S scheduler (WRR) takes turns between the active channels
          on the single M_AXIS_MM2S stream. */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS)
        {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. Poll every channel until all its descriptors are completed */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, ch), NUM_PKTS, "TX") != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, ch), NUM_PKTS, "RX") != XST_SUCCESS)
        {
            return XST_FAILURE;
        }
    }

    /* 5. Registers after the transfer: CHEN, Fetch, status per channel */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++)
    {
        if (check_data(ch) != XST_SUCCESS)
        {
            failed++;
        }
    }
    if (failed)
    {
        xil_printf("FAIL: data mismatch in %d channel(s)\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d channels x %d packets of %d bytes, each on its own channel\r\n",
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

    /* Polling mode: no interrupts for this channel */
    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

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

    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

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
/* Poll a channel until 'expected' descriptors are completed               */
/* ---------------------------------------------------------------------- */
static int wait_done(XMcdma_ChanCtrl *chan, int expected, const char *name)
{
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    u32 timeout = POLL_TIMEOUT;
    int id = chan->Chan_id;
    int wrong_sb = 0;
    int done = 0;
    int n;
    int i;

    while (done < expected)
    {
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0)
        {
            if (--timeout == 0)
            {
                xil_printf("%s ch%d: TIMEOUT, only %d/%d completed\r\n",
                           name, id, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n; i++)
        {
            u32 buf = XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
            u32 sts, len;

            if (chan->IsRxChan)
            {
                u32 sb = XMcDma_GetBdSbandStats(bd);
                u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
                u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
                u32 tuser = sb & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

                sts = XMcDma_BdGetSts(bd);
                len = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
                xil_printf("RX ch%d BD %d: buf 0x%08x, %d bytes, status 0x%08x, "
                           "TID %d TDEST %d TUSER %d\r\n",
                           id, done + i, buf, len,
                           sts & XMCDMA_BD_STS_ALL_MASK, tid, tdest, tuser);

                /* The packet must come from TX channel 'id' (TID) and have
                   been routed by TDEST = id - 1 */
                if (tid != (u32)id || tdest != (u32)(id - 1))
                {
                    wrong_sb++;
                }
            }
            else
            {
                /* TX: only check the status, the RX lines say more */
                sts = XMcDma_TxBdGetSts(bd);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK))
            {
                xil_printf("%s ch%d: BD error, status 0x%08x\r\n", name, id, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS)
        {
            xil_printf("%s ch%d: BdChainFree failed\r\n", name, id);
            return XST_FAILURE;
        }
        done += n;
    }

    xil_printf("%s ch%d: %d/%d descriptors completed\r\n", name, id, done, expected);
    if (wrong_sb)
    {
        xil_printf("%s ch%d: %d packets with wrong TID/TDEST (expected TID %d TDEST %d)\r\n",
                   name, id, wrong_sb, id, id - 1);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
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