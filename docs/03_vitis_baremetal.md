# 3. Aplicación bare-metal en Vitis: MCDMA paso a paso

El código va por etapas. Créalo en `Vitis/mcdma_app/src/main.c` copiando los bloques **en el
orden en que aparecen**: al terminar la etapa 1 tendrás un programa completo que compila. Las
etapas siguientes son **cambios numerados** sobre ese archivo.

| Etapa | Qué aprende | Estado |
|---|---|---|
| 1 | Un canal (TX1 → RX1) en loopback, por polling. API del driver, sideband `TID`/`TUSER`/`TDEST` | ✅ verificada en la placa |
| 2 | Los 4 canales a la vez, por polling: cada paquete cae en su canal RX | — |
| 3 | Interrupciones por canal (GIC 61..68) y coalescing | — |
| 4 | Scheduler y carga desigual entre canales | — |

## 3.0 Preparar el workspace

Sigue [Vitis/README.md](../Vitis/README.md). En **Git Bash**:

```bash
cd /c/GitHub/PYNQ_MultichannelDma_prj/Vitis
export PATH="/c/Xilinx/Vitis/2022.2/bin:$PATH"   # solo para esta terminal
xsct.bat platform.tcl     # crea mcdma_platform/ desde Products/mcdma_bd_wrapper.xsa
xsct.bat app.tcl          # crea mcdma_app (Empty Application en C)
```

`app.tcl` crea `mcdma_app/src/` con `lscript.ld` y sin `main.c`: ese archivo lo creas tú.

Datos de tu hardware (salen de `xparameters.h` del BSP, ya comprobados con tu XSA v0.0.1):

| Qué | Macro | Valor |
|---|---|---|
| Device ID del MCDMA | `XPAR_MCDMA_0_DEVICE_ID` | 0 |
| Base de registros | `XPAR_MCDMA_0_BASEADDR` | `0x43C0_0000` |
| Canales TX / RX | `XPAR_MCDMA_0_NUM_MM2S_CHANNELS` / `..._S2MM_CHANNELS` | 4 / 4 |
| Ancho de longitud | `XPAR_MCDMA_0_SG_LENGTH_WIDTH` | 23 bits (máx. 8 MB − 1 por descriptor) |
| IRQ MM2S canal 1..4 | `XPAR_FABRIC_MCDMA_0_MM2S_CH1_INTROUT_VEC_ID` … | 61..64 |
| IRQ S2MM canal 1..4 | `XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID` … | 65..68 |
| DDR visible | `XPAR_PS7_DDR_0_S_AXI_BASEADDR` … `HIGHADDR` | `0x0010_0000` … `0x1FFF_FFFF` |

## 3.1 Mapa de memoria de la prueba

El programa (`lscript.ld`) vive al inicio de la DDR. Las estructuras del DMA van lejos de él, en
direcciones fijas (así es fácil inspeccionarlas con el debugger):

| Región | Dirección | Contenido |
|---|---|---|
| BDs TX (MM2S) | `0x1000_0000` | Cadena de descriptores de transmisión |
| BDs RX (S2MM) | `0x1001_0000` | Cadena de descriptores de recepción |
| Buffers TX | `0x1100_0000` | Datos a enviar |
| Buffers RX | `0x1200_0000` | Datos recibidos |

Los descriptores ocupan 64 bytes y deben estar alineados a 64 (`XMCDMA_BD_MINIMUM_ALIGNMENT`).
En la etapa 2 cada canal tendrá su propia cadena dentro de estas regiones.

## 3.2 Referencia: la API del driver `xmcdma` (v1.7)

Incluye `xmcdma.h`, `xmcdma_hw.h`, `xil_cache.h` y `xparameters.h`. Comparada con `xaxidma`
del proyecto SG, la API es más corta: **no hay `Alloc`, `Clone` ni `Start`**. Cada canal es un
`XMcdma_ChanCtrl` con su propia cadena de descriptores.

| Paso | `xaxidma` (proyecto SG) | `xmcdma` (este proyecto) |
|---|---|---|
| Inicializar | `XAxiDma_LookupConfig` + `CfgInitialize` | `XMcdma_LookupConfig` + `XMcDma_CfgInitialize` (también resetea el IP) |
| Elegir canal | `XAxiDma_GetTxRing` / `GetRxRing` | `XMcdma_GetMcdmaTxChan(&dma, ch)` / `XMcdma_GetMcdmaRxChan(&dma, ch)`, con **ch = 1..4** |
| Crear la cadena | `BdRingCntCalc` + `BdRingCreate` + `BdRingClone` | `XMcDma_ChanBdCreate(chan, dirección, n_bds)` |
| Preparar un descriptor | `BdRingAlloc` + `BdSetBufAddr` + `BdSetLength` | `XMcDma_ChanSubmit(chan, buffer, bytes)` (toma el siguiente libre) |
| SOF / EOF (solo TX) | `XAxiDma_BdSetCtrl` (bits 27/26) | `XMcDma_BdSetCtrl(bd, SOF \| EOF)` (bits **31/30**) |
| Sideband TX | — | `XMcDma_BdSetCtrlSideBand(bd, tid, tuser)` |
| Entregar y arrancar | `BdRingToHw` + `BdRingStart` | `XMcDma_ChanToHw(chan)`: CURDESC, CCR.RS, CR.Fetch, TAILDESC y CHEN |
| Recoger los terminados | `BdRingFromHw` | `XMcdma_BdChainFromHW(chan, límite, &bd)` |
| Estado / bytes | `BdGetSts`, `BdGetActualLength` | RX: `XMcDma_BdGetSts`, `XMcDma_BdGetActualLength`. TX: `XMcDma_TxBdGetSts`, `XMcDma_TxBdGetActualLength` |
| Sideband RX | — | `XMcDma_GetBdSbandStats(bd)`: TID, **TDEST**, TUSER |
| Liberar | `BdRingFree` | `XMcdma_BdChainFree(chan, n, bd)` |

Dos detalles del driver que conviene saber (los vimos en `xmcdma_bd.c` / `xmcdma_bd.h`):

- `XMcDma_ChanSubmit` escribe en el descriptor **solo la longitud**: SOF/EOF y el sideband se
  ponen después, sobre el mismo descriptor, y luego hay que volver a hacer *flush* de ese
  descriptor. Por eso guardamos el puntero con `XMcdma_GetChanCurBd(chan)` **antes** del submit.
- El STATUS no está en el mismo sitio en TX y en RX: RX en `0x18` (`XMcDma_BdGetSts`) y TX en
  `0x1C` (`XMcDma_TxBdGetSts`), porque en TX `0x18` es el sideband de control. Además estas
  macros **no** enmascaran: devuelven la palabra completa (estado + bytes). Para ver solo los
  bits de estado se hace `& XMCDMA_BD_STS_ALL_MASK` (`0xFC00_0000`), y para los bytes se usa
  `GetActualLength` con `chan->MaxTransferLen` (`0x7F_FFFF`, 23 bits).

## 3.3 Etapa 1 — Un canal en loopback, por polling

Objetivo: por el **canal 1** enviar **8 paquetes de 1 KB** (un descriptor por paquete) y
recibirlos en el canal RX 1. Además, en cada paquete TX ponemos `TID = 1` y `TUSER = número de
paquete`, y comprobamos que llegan en el descriptor RX junto con el `TDEST`.

### Bloque 1 — Cabecera: includes, mapa de memoria y prototipos

```c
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
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define CHAN               1             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors in the chain    */
#define NUM_PKTS           8
#define PKT_BYTES          1024
#define PKT_WORDS          (PKT_BYTES / 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)

#define POLL_TIMEOUT       10000000U

static XMcdma Mcdma;

static int setup_rx(XMcdma *dma);
static int setup_tx_and_send(XMcdma *dma);
static int wait_done(XMcdma_ChanCtrl *chan, int expected, const char *name);
static int check_data(void);
static void print_regs(XMcdma *dma);
```

### Bloque 2 — `main()`

Mismo orden que en el proyecto SG: **RX se arma antes que TX**, para que el receptor esté
listo cuando los datos den la vuelta por la FIFO. Al final se imprimen los registros para
relacionarlos con la teoría.

```c
int main(void)
{
    XMcdma_Config *cfg;
    int status;

    xil_printf("\r\n=== AXI MCDMA loopback, channel %d (polling) ===\r\n", CHAN);

    /* 1. Initialize the driver (it also resets the MCDMA) */
    cfg = XMcdma_LookupConfig(XPAR_MCDMA_0_DEVICE_ID);
    if (cfg == NULL) {
        xil_printf("ERROR: no config for MCDMA %d\r\n", XPAR_MCDMA_0_DEVICE_ID);
        return XST_FAILURE;
    }
    status = XMcDma_CfgInitialize(&Mcdma, cfg);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: CfgInitialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    xil_printf("MCDMA at 0x%08x: %d TX channels, %d RX channels, "
               "length width %d bits\r\n",
               (u32)cfg->BaseAddress, cfg->TxNumChannels,
               cfg->RxNumChannels, (int)cfg->MaxTransferlen);

    /* 2. RX first: the receiver must be ready before data leaves MM2S */
    status = setup_rx(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_rx failed\r\n");
        return XST_FAILURE;
    }

    /* 3. Fill TX buffers and start the TX chain */
    status = setup_tx_and_send(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_tx_and_send failed\r\n");
        return XST_FAILURE;
    }

    /* 4. Poll until all descriptors are completed by the hardware */
    if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, CHAN), NUM_PKTS, "TX")
        != XST_SUCCESS) {
        return XST_FAILURE;
    }
    if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, CHAN), NUM_PKTS, "RX")
        != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* 5. Registers after the transfer: RS, CHEN, Fetch, channel status */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data */
    if (check_data() != XST_SUCCESS) {
        xil_printf("FAIL: data mismatch\r\n");
        return XST_FAILURE;
    }

    xil_printf("PASS: %d packets of %d bytes received correctly on channel %d\r\n",
               NUM_PKTS, PKT_BYTES, CHAN);
    return XST_SUCCESS;
}
```

### Bloque 3 — `setup_rx()` — canal RX 1 (S2MM)

Crea la cadena de 16 descriptores en `0x1001_0000`, entrega 8 (uno por buffer de 1 KB) y arranca
el canal. `XMcDma_ChanToHw` hace la secuencia de arranque de la teoría (sección *Secuencia de
arranque* de [00_teoria_mcdma.md](00_teoria_mcdma.md)): escribe CURDESC, pone **RS** en el CCR
común de S2MM, el bit **Fetch** en el CR del canal, escribe TAILDESC y activa el canal en
**CHEN**.

```c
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUFFER_BASE, TOTAL_BYTES);

    /* One descriptor per buffer: ChanSubmit fills buffer address and
       length of the next free descriptor and flushes it */
    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ChanSubmit failed (%d)\r\n", status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS=1, CR.Fetch=1, TAILDESC, CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
        xil_printf("RX ChanToHw failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    xil_printf("RX ch%d: %d descriptors in the chain, %d armed\r\n",
               CHAN, BDS_PER_CHAN, NUM_PKTS);
    return XST_SUCCESS;
}
```

### Bloque 4 — `setup_tx_and_send()` — canal TX 1 (MM2S)

Llena los buffers con el patrón `0xCCPPWWWW` (canal, paquete, palabra) y, por cada paquete:
`ChanSubmit` (dirección y longitud), **SOF + EOF**, sideband (`TID`, `TUSER`) y *flush* del
descriptor. Al final `ChanToHw` arranca el canal y los datos salen.

```c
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW */
    for (p = 0; p < NUM_PKTS; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)CHAN << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    /* The DMA reads DDR, not the CPU cache: push the data to DDR */
    Xil_DCacheFlushRange(TX_BUFFER_BASE, TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++) {
        /* The descriptor ChanSubmit is about to fill */
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ChanToHw failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    xil_printf("TX ch%d: %d descriptors sent\r\n", CHAN, NUM_PKTS);
    return XST_SUCCESS;
}
```

### Bloque 5 — `wait_done()` — esperar a que el hardware complete los descriptores

`XMcdma_BdChainFromHW` devuelve cuántos descriptores tienen el bit **Cmplt** (y ya los devuelve a
la cadena como libres). Para RX además leemos la palabra de sideband: aquí vemos **en qué
`TDEST` llegó el paquete** y el `TID`/`TUSER` que pusimos en TX. `XMcdma_BdChainFree` borra los
descriptores procesados.

```c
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

    while (done < expected) {
        /* Descriptors the HW has finished (Cmplt bit set); the driver
           invalidates them in the cache before reading */
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0) {
            if (--timeout == 0) {
                xil_printf("%s: TIMEOUT, only %d/%d completed\r\n",
                           name, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n; i++) {
            u32 buf = XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
            u32 sts, len;

            if (chan->IsRxChan) {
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
            } else {
                /* TX: STATUS is at 0x1C (0x18 holds the TX sideband) */
                sts = XMcDma_TxBdGetSts(bd);
                len = XMcDma_TxBdGetActualLength(bd, chan->MaxTransferLen);
                xil_printf("%s BD %d: buf 0x%08x, %d bytes, status 0x%08x\r\n",
                           name, done + i, buf, len,
                           sts & XMCDMA_BD_STS_ALL_MASK);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
                xil_printf("%s: BD error, status 0x%08x\r\n", name, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        /* Clear the descriptors so they can be reused */
        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
            xil_printf("%s: BdChainFree failed\r\n", name);
            return XST_FAILURE;
        }
        done += n;
    }

    xil_printf("%s: %d/%d descriptors completed\r\n", name, done, expected);
    return XST_SUCCESS;
}
```

### Bloque 6 — `print_regs()` — los registros después de la transferencia

Lee los registros comunes (CCR, CSR, CHEN) y los del canal (CR, SR) de MM2S y S2MM, con los
offsets de la teoría. S2MM es lo mismo que MM2S desplazado `0x500` (`XMCDMA_RX_OFFSET`).

```c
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
```

### Bloque 7 — `check_data()` — comparar RX contra TX

El DMA escribió la DDR sin pasar por la caché del ARM: hay que **invalidar** la caché de los
buffers RX antes de leerlos.

```c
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

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  word %d: expected 0x%08x, got 0x%08x\r\n",
                           i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data: %d errors\r\n", errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

### Compilar

En Git Bash, desde `Vitis/`:

```bash
xsct.bat -eval "setws .; app build -name mcdma_app"
```

### Ejecutar

Placa en modo **JTAG**, USB conectado y un terminal serie abierto a **115200 8N1** en el COM de
la placa. Desde `Vitis/`:

```bash
xsct.bat run.tcl
```

### Qué esperar

Salida obtenida en la PYNQ-Z2 (XSA v0.0.1):

```
=== AXI MCDMA loopback, channel 1 (polling) ===
MCDMA at 0x43C00000: 4 TX channels, 4 RX channels, length width 23 bits
RX ch1: 16 descriptors in the chain, 8 armed
TX ch1: 8 descriptors sent
TX BD 0: buf 0x11000000, 1024 bytes, status 0x80000000
...
TX BD 7: buf 0x11001C00, 1024 bytes, status 0x80000000
TX: 8/8 descriptors completed
RX BD 0: buf 0x12000000, 1024 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 0
...
RX BD 7: buf 0x12001C00, 1024 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 7
RX: 8/8 descriptors completed
MM2S: CCR 0x00010001 CSR 0x00000002 CHEN 0x00000001 | ch1 CR 0x00010001 SR 0x00010021
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x00000001 | ch1 CR 0x00010101 SR 0x00010121
check_data: 0 errors
PASS: 8 packets of 1024 bytes received correctly on channel 1
```

Cómo leerla:

- `status 0x8000_0000` → bit 31 **Cmplt**. En RX, `0x0C00_0000` son **RXSOF/RXEOF** (bits
  27/26): el paquete empezó y terminó en ese descriptor gracias a `TLAST`.
- **`TDEST 0`**: el canal 1 sale con `TDEST = 0` (el `TDEST` es el número de canal empezando
  en 0, confirmado en la placa) y el S2MM lo manda al canal RX 1. En la etapa 2 los canales 2..4 deben llegar con
  `TDEST` 1..3.
- **`TID 1` y `TUSER 0..7`**: el sideband que pusimos en TX llegó intacto. Eso confirma que la
  FIFO propaga `TID` y `TUSER` (Paso 4 del block design).
- Registros (bits con `xmcdma_hw.h`):

  | Registro | Valor | Lectura |
  |---|---|---|
  | CSR (MM2S y S2MM) | `0x0000_0002` | bit 0 **Halted** = 0 (el bloque corre), bit 1 **Idle** = 1 (ya no hay trabajo) |
  | CHEN | `0x0000_0001` | solo el canal 1 habilitado (lo hizo `ChanToHw`) |
  | CR canal 1 | `0x0001_0001` | bit 0 **Fetch** = 1; `[23:16]` **coalescing** = 1 (valor por defecto); bits 5..7 (IRQ) a 0: polling |
  | CR canal 1 (S2MM) | `0x0001_0101` | además `[15:8]` = 1: umbral de coalescing de *packet drop*, que solo existe en S2MM |
  | SR canal 1 | `0x0001_0021` / `0x0001_0121` | bit 5 **IOC** = 1: el canal terminó paquetes aunque la interrupción esté deshabilitada (como en el AXI DMA, el estado se marca igual); `[23:16]` y `[15:8]` muestran los contadores de coalescing |
  | CCR | `0x0001_0001` / `0x0001_0101` | bit 0 **RS** = 1. Los bits altos repiten los del CR del canal 1; el driver solo define RS y Reset en el CCR, así que no los usamos |

Si falla:

| Síntoma | Causa probable |
|---|---|
| `RX: TIMEOUT, only 0/8` y TX completo | La FIFO no está en el camino o no propaga `TLAST`; o RX no arrancó |
| `TX: TIMEOUT, only 0/8` | El canal TX no arrancó (mira CHEN y el bit Fetch del CR) o el MCDMA no ve la DDR |
| `BD error, status 0x9...` / `0xa...` / `0xc...` | Error interno / de esclavo / de decodificación: dirección de buffer fuera de la DDR |
| `check_data` con errores | Falta *flush* de TX o *invalidate* de RX |

### Checklist de la etapa 1

- [x] Compila sin warnings.
- [x] TX y RX: 8/8 descriptores completados, sin errores.
- [x] RX llega con `TDEST 0`, `TID 1` y `TUSER` 0..7.
- [x] `check_data: 0 errors` y `PASS`.

<details>
<summary><b>Archivo completo de referencia — etapa 1 (<code>main.c</code>)</b></summary>

```c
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
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define CHAN               1             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors in the chain    */
#define NUM_PKTS           8
#define PKT_BYTES          1024
#define PKT_WORDS          (PKT_BYTES / 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)

#define POLL_TIMEOUT       10000000U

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
    if (cfg == NULL) {
        xil_printf("ERROR: no config for MCDMA %d\r\n", XPAR_MCDMA_0_DEVICE_ID);
        return XST_FAILURE;
    }
    status = XMcDma_CfgInitialize(&Mcdma, cfg);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: CfgInitialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    xil_printf("MCDMA at 0x%08x: %d TX channels, %d RX channels, "
               "length width %d bits\r\n",
               (u32)cfg->BaseAddress, cfg->TxNumChannels,
               cfg->RxNumChannels, (int)cfg->MaxTransferlen);

    /* 2. RX first: the receiver must be ready before data leaves MM2S */
    status = setup_rx(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_rx failed\r\n");
        return XST_FAILURE;
    }

    /* 3. Fill TX buffers and start the TX chain */
    status = setup_tx_and_send(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_tx_and_send failed\r\n");
        return XST_FAILURE;
    }

    /* 4. Poll until all descriptors are completed by the hardware */
    if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, CHAN), NUM_PKTS, "TX")
        != XST_SUCCESS) {
        return XST_FAILURE;
    }
    if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, CHAN), NUM_PKTS, "RX")
        != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* 5. Registers after the transfer: RS, CHEN, Fetch, channel status */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data */
    if (check_data() != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUFFER_BASE, TOTAL_BYTES);

    /* One descriptor per buffer: ChanSubmit fills buffer address and
       length of the next free descriptor and flushes it */
    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ChanSubmit failed (%d)\r\n", status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS=1, CR.Fetch=1, TAILDESC, CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ChanBdCreate failed (%d)\r\n", status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW */
    for (p = 0; p < NUM_PKTS; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)CHAN << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    /* The DMA reads DDR, not the CPU cache: push the data to DDR */
    Xil_DCacheFlushRange(TX_BUFFER_BASE, TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++) {
        /* The descriptor ChanSubmit is about to fill */
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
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

    while (done < expected) {
        /* Descriptors the HW has finished (Cmplt bit set); the driver
           invalidates them in the cache before reading */
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0) {
            if (--timeout == 0) {
                xil_printf("%s: TIMEOUT, only %d/%d completed\r\n",
                           name, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n; i++) {
            u32 buf = XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
            u32 sts, len;

            if (chan->IsRxChan) {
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
            } else {
                /* TX: STATUS is at 0x1C (0x18 holds the TX sideband) */
                sts = XMcDma_TxBdGetSts(bd);
                len = XMcDma_TxBdGetActualLength(bd, chan->MaxTransferLen);
                xil_printf("%s BD %d: buf 0x%08x, %d bytes, status 0x%08x\r\n",
                           name, done + i, buf, len,
                           sts & XMCDMA_BD_STS_ALL_MASK);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
                xil_printf("%s: BD error, status 0x%08x\r\n", name, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        /* Clear the descriptors so they can be reused */
        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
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

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  word %d: expected 0x%08x, got 0x%08x\r\n",
                           i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data: %d errors\r\n", errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

</details>
