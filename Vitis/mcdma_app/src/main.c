/*
 * AXI MCDMA - Stage 1: one channel, loopback with polling
 *
 * MM2S ch1 -> AXI4-Stream Data FIFO -> S2MM ch1
 * Sends NUM_PKTS packets of PKT_BYTES (1 packet = 1 descriptor) on
 * channel 1 and checks that they come back unchanged, on RX channel 1,
 * with the TID/TUSER we put in the TX descriptors.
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

#define CHAN 1          /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN 16 /* descriptors in the chain    */
#define NUM_PKTS 8
#define PKT_BYTES 1024
#define PKT_WORDS (PKT_BYTES / 4)
#define TOTAL_BYTES (NUM_PKTS * PKT_BYTES)

#define POLL_TIMEOUT 10000000U

static XMcdma Mcdma;

static int setup_rx(XMcdma *dma);
static int setup_tx_and_send(XMcdma *dma);
static int wait_done(XMcdma_ChanCtrl *chan, int expected, const char *name);
static int check_data(void);
static void print_regs(XMcdma *dma);

int main(void)
{
    XMcdma_Config *cfg;
    int status;

    xil_printf("\r\n=== AXI MCDMA loopback, channel %d (polling) ===\r\n", CHAN);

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

    /* 2. RX first: the receiver must be ready before data leaves MM2S */
    status = setup_rx(&Mcdma);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: setup_rx failed\r\n");
        return XST_FAILURE;
    }

    /* 3. Fill TX buffers and start the TX chain */
    status = setup_tx_and_send(&Mcdma);
    if (status != XST_SUCCESS)
    {
        xil_printf("ERROR: setup_tx_and_send failed\r\n");
        return XST_FAILURE;
    }

    /* 4. Poll until all descriptors are completed by the hardware */
    if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, CHAN), NUM_PKTS, "TX") != XST_SUCCESS)
    {
        return XST_FAILURE;
    }
    if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, CHAN), NUM_PKTS, "RX") != XST_SUCCESS)
    {
        return XST_FAILURE;
    }

    /* 5. Registers after the transfer: RS, CHEN, Fetch, channel status */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data */
    if (check_data() != XST_SUCCESS)
    {
        xil_printf("FAIL: data mismatch\r\n");
        return XST_FAILURE;
    }

    xil_printf("PASS: %d packets of %d bytes received correctly on channel %d\r\n",
               NUM_PKTS, PKT_BYTES, CHAN);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* RX (S2MM) channel CHAN: one descriptor per receive buffer               */
/* ---------------------------------------------------------------------- */
static int setup_rx(XMcdma *dma)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaRxChan(dma, CHAN);
    UINTPTR buf = RX_BUFFER_BASE;
    u32 *rx = (u32 *)RX_BUFFER_BASE;
    int status;
    int i;

    /* Polling mode: no interrupts for this channel */
    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

    /* Build the chain of BDS_PER_CHAN descriptors in DDR (circular list,
       64-byte aligned). The driver flushes them from the cache. */
    status = XMcDma_ChanBdCreate(chan, RX_BD_SPACE_BASE, BDS_PER_CHAN);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUFFER_BASE, TOTAL_BYTES);

    /* One descriptor per buffer: ChanSubmit fills buffer address and
       length of the next free descriptor and flushes it */
    for (i = 0; i < NUM_PKTS; i++)
    {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS)
        {
            xil_printf("RX ChanSubmit failed (%d)\r\n", status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS=1, CR.Fetch=1, TAILDESC, CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS)
    {
        xil_printf("RX ChanToHw failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    xil_printf("RX ch%d: %d descriptors in the chain, %d armed\r\n",
               CHAN, BDS_PER_CHAN, NUM_PKTS);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* TX (MM2S) channel CHAN: one descriptor per packet, with SOF and EOF     */
/* ---------------------------------------------------------------------- */
static int setup_tx_and_send(XMcdma *dma)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaTxChan(dma, CHAN);
    XMcdma_Bd *bd;
    UINTPTR buf = TX_BUFFER_BASE;
    u32 *tx = (u32 *)TX_BUFFER_BASE;
    int status;
    int p, w;

    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

    status = XMcDma_ChanBdCreate(chan, TX_BD_SPACE_BASE, BDS_PER_CHAN);
    if (status != XST_SUCCESS)
    {
        xil_printf("TX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW */
    for (p = 0; p < NUM_PKTS; p++)
    {
        for (w = 0; w < PKT_WORDS; w++)
        {
            tx[p * PKT_WORDS + w] = ((u32)CHAN << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    /* The DMA reads DDR, not the CPU cache: push the data to DDR */
    Xil_DCacheFlushRange(TX_BUFFER_BASE, TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++)
    {
        /* The descriptor ChanSubmit is about to fill */
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS)
        {
            xil_printf("TX ChanSubmit failed (%d)\r\n", status);
            return XST_FAILURE;
        }

        /* 1 packet = 1 descriptor: start and end of frame (bits 31/30).
           ChanSubmit only writes the length, so SOF/EOF go after it. */
        XMcDma_BdSetCtrl(bd, XMCDMA_BD_CTRL_SOF_MASK | XMCDMA_BD_CTRL_EOF_MASK);

        /* Sideband of the stream: TID = channel, TUSER = packet number.
           They come back in the RX descriptor (SIDEBAND_STATUS). */
        XMcDma_BdSetCtrlSideBand(bd, CHAN, p);

        /* We changed the descriptor after the driver flushed it */
        Xil_DCacheFlushRange((UINTPTR)bd, XMCDMA_BD_MINIMUM_ALIGNMENT);

        buf += PKT_BYTES;
    }

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS)
    {
        xil_printf("TX ChanToHw failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    xil_printf("TX ch%d: %d descriptors sent\r\n", CHAN, NUM_PKTS);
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
    int done = 0;
    int n;
    int i;

    while (done < expected)
    {
        /* Descriptors the HW has finished (Cmplt bit set); the driver
           invalidates them in the cache before reading */
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0)
        {
            if (--timeout == 0)
            {
                xil_printf("%s: TIMEOUT, only %d/%d completed\r\n",
                           name, done, expected);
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
                /* RX: STATUS at 0x18, sideband (TID/TDEST/TUSER) at 0x1C */
                u32 sb = XMcDma_GetBdSbandStats(bd);
                sts = XMcDma_BdGetSts(bd);
                len = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
                xil_printf("%s BD %d: buf 0x%08x, %d bytes, status 0x%08x, "
                           "TID %d TDEST %d TUSER %d\r\n",
                           name, done + i, buf, len,
                           sts & XMCDMA_BD_STS_ALL_MASK,
                           (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24,
                           (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16,
                           sb & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK);
            }
            else
            {
                /* TX: STATUS is at 0x1C (0x18 holds the TX sideband) */
                sts = XMcDma_TxBdGetSts(bd);
                len = XMcDma_TxBdGetActualLength(bd, chan->MaxTransferLen);
                xil_printf("%s BD %d: buf 0x%08x, %d bytes, status 0x%08x\r\n",
                           name, done + i, buf, len,
                           sts & XMCDMA_BD_STS_ALL_MASK);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK))
            {
                xil_printf("%s: BD error, status 0x%08x\r\n", name, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        /* Clear the descriptors so they can be reused */
        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS)
        {
            xil_printf("%s: BdChainFree failed\r\n", name);
            return XST_FAILURE;
        }
        done += n;
    }

    xil_printf("%s: %d/%d descriptors completed\r\n", name, done, expected);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Common and channel registers (offsets in docs/00_teoria_mcdma.md)       */
/* ---------------------------------------------------------------------- */
static void print_regs(XMcdma *dma)
{
    UINTPTR base = dma->Config.BaseAddress;
    u32 ch = (CHAN - 1) * XMCDMA_NXTCHAN_OFFSET;

    xil_printf("MM2S: CCR 0x%08x CSR 0x%08x CHEN 0x%08x | ch%d CR 0x%08x SR 0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(base, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(base, XMCDMA_CHEN_OFFSET),
               CHAN,
               XMcdma_ReadReg(base, XMCDMA_CR_OFFSET + ch),
               XMcdma_ReadReg(base, XMCDMA_SR_OFFSET + ch));

    base += XMCDMA_RX_OFFSET;
    xil_printf("S2MM: CCR 0x%08x CSR 0x%08x CHEN 0x%08x | ch%d CR 0x%08x SR 0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(base, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(base, XMCDMA_CHEN_OFFSET),
               CHAN,
               XMcdma_ReadReg(base, XMCDMA_CR_OFFSET + ch),
               XMcdma_ReadReg(base, XMCDMA_SR_OFFSET + ch));
}

/* ---------------------------------------------------------------------- */
/* Compare RX against TX                                                  */
/* ---------------------------------------------------------------------- */
static int check_data(void)
{
    u32 *tx = (u32 *)TX_BUFFER_BASE;
    u32 *rx = (u32 *)RX_BUFFER_BASE;
    int errors = 0;
    int i;

    /* The DMA wrote DDR behind the CPU's back: discard stale cache lines */
    Xil_DCacheInvalidateRange(RX_BUFFER_BASE, TOTAL_BYTES);

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++)
    {
        if (rx[i] != tx[i])
        {
            if (errors < 10)
            {
                xil_printf("  word %d: expected 0x%08x, got 0x%08x\r\n",
                           i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data: %d errors\r\n", errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}