# 3. Aplicación bare-metal en Vitis: MCDMA paso a paso

El código va por etapas. Créalo en `Vitis/mcdma_app/src/main.c` copiando los bloques **en el
orden en que aparecen**: al terminar la etapa 1 tendrás un programa completo que compila. Las
etapas siguientes son **cambios numerados** sobre ese archivo.

| Etapa | Qué aprende | Estado |
|---|---|---|
| 1 | Un canal (TX1 → RX1) en loopback, por polling. API del driver, sideband `TID`/`TUSER`/`TDEST` | ✅ verificada en la placa |
| 2 | Los 4 canales a la vez, por polling: cada paquete cae en su canal RX | ✅ verificada en la placa |
| 3 | Interrupciones por canal (GIC 61..68) y coalescing | ✅ verificada en la placa, con el experimento |
| 4 | Scheduler WRR (pesos) y carga desigual entre canales | ✅ verificada en la placa (A, B, B2) |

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
  | CCR | `0x0001_0001` / `0x0001_0101` | bit 0 **RS** = 1. Los bits altos (`0x0001_0000`, y `0x100` en S2MM) **no** son copia del CR: en la etapa 3 el CR cambia a `0xFF04_00A1` y el CCR sigue igual. El driver solo define RS y Reset en el CCR, así que no los interpretamos |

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

## 3.4 Etapa 2 — Los 4 canales a la vez, por polling

Objetivo: los **4 canales TX** envían cada uno 8 paquetes de 1 KB desde sus propios buffers, todos
por el **mismo** `M_AXIS_MM2S`. El MCDMA marca cada paquete con `TDEST = canal − 1`, la FIFO lo
deja pasar y el S2MM lo escribe con los descriptores del canal RX que corresponde. Comprobamos
tres cosas por paquete: el **`TDEST`** (por dónde lo enrutó el MCDMA), el **`TID`** (de qué canal
TX salió, lo pusimos en el descriptor) y los **datos** (`0xCCPPWWWW` lleva el canal en el byte
alto).

Qué cambia respecto a la etapa 1:

- Cada canal tiene **su propia cadena** de descriptores y **sus propios buffers**:

  | Canal | BDs TX | BDs RX | Buffers TX | Buffers RX |
  |---|---|---|---|---|
  | 1 | `0x1000_0000` | `0x1001_0000` | `0x1100_0000` | `0x1200_0000` |
  | 2 | `0x1000_1000` | `0x1001_1000` | `0x1101_0000` | `0x1201_0000` |
  | 3 | `0x1000_2000` | `0x1001_2000` | `0x1102_0000` | `0x1202_0000` |
  | 4 | `0x1000_3000` | `0x1001_3000` | `0x1103_0000` | `0x1203_0000` |

- `XMcDma_ChanToHw` se llama una vez **por canal**: la primera vez pone **RS** en el CCR común;
  las siguientes solo hacen Fetch, TAILDESC y su bit de **CHEN** (al final `CHEN = 0xF`).
- Se arman **los 4 RX antes que cualquier TX**: un paquete cuyo `TDEST` apunta a un canal RX sin
  descriptores no tiene dónde escribirse.

Son 9 cambios sobre tu `main.c` de la etapa 1. Los includes y `static XMcdma Mcdma;` no cambian.

### Cambio 1 — Cabecera del archivo

Reemplaza el comentario del principio del archivo (antes de `#include "xparameters.h"`) por este:

```c
/*
 * AXI MCDMA - Stage 2: four channels, loopback with polling
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * Every channel sends NUM_PKTS packets of PKT_BYTES (1 packet = 1
 * descriptor) from its own buffers. All of them share one stream: the
 * MCDMA tags each packet with TDEST = channel - 1, and S2MM uses that
 * TDEST to write it with the descriptors of the same RX channel.
 */
```

### Cambio 2 — Mapa de memoria por canal

Reemplaza el bloque de `#define` desde `TX_BD_SPACE_BASE` hasta `TOTAL_BYTES` (incluido) por este. Desaparece `CHAN` y aparecen `NUM_CHANS` y las macros que dan la dirección de cada canal:

```c
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_CHANS          4             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors per channel     */
#define NUM_PKTS           8             /* packets per channel         */
#define PKT_BYTES          1024
#define PKT_WORDS          (PKT_BYTES / 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)   /* per channel      */

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE     0x1000U       /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE    0x10000U      /* 8 KB used per channel       */
#define TX_BD_BASE(ch)     (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch)    (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
```

### Cambio 3 — Prototipos

Reemplaza los cinco prototipos por estos: `setup_rx`, `setup_tx_and_send` y `check_data` reciben ahora el número de canal.

```c
static int setup_rx(XMcdma *dma, int ch);
static int setup_tx_and_send(XMcdma *dma, int ch);
static int wait_done(XMcdma_ChanCtrl *chan, int expected, const char *name);
static int check_data(int ch);
static void print_regs(XMcdma *dma);
```

### Cambio 4 — Nuevo `main()`

Reemplaza tu `main()` completo por este. Arma el RX de los 4 canales, luego arranca los 4 TX y espera canal por canal:

```c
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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }

    /* 2. RX first, ALL channels: a packet whose TDEST points to an RX
          channel that is not ready cannot be written to memory */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 3. TX: each channel starts sending as soon as its ChanToHw runs.
          The MM2S scheduler (WRR) takes turns between the active channels
          on the single M_AXIS_MM2S stream. */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. Poll every channel until all its descriptors are completed */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, ch), NUM_PKTS, "TX")
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, ch), NUM_PKTS, "RX")
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
    }

    /* 5. Registers after the transfer: CHEN, Fetch, status per channel */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
        xil_printf("FAIL: data mismatch in %d channel(s)\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d channels x %d packets of %d bytes, each on its own channel\r\n",
               NUM_CHANS, NUM_PKTS, PKT_BYTES);
    return XST_SUCCESS;
}
```

### Cambio 5 — `setup_rx()` por canal

Reemplaza tu `setup_rx()` completa (con su comentario de cabecera) por esta. Lo único que cambia: recibe `ch` y usa las direcciones de ese canal.

```c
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    /* One descriptor per buffer */
    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    xil_printf("RX ch%d: BDs at 0x%08x, buffers at 0x%08x, %d armed\r\n",
               ch, RX_BD_BASE(ch), RX_BUF_BASE(ch), NUM_PKTS);
    return XST_SUCCESS;
}
```

### Cambio 6 — `setup_tx_and_send()` por canal

Reemplaza tu `setup_tx_and_send()` completa por esta. Igual que antes, pero con `ch`: el patrón y el `TID` llevan el número de canal.

```c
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW.
       A packet that lands on the wrong RX channel shows the wrong CC. */
    for (p = 0; p < NUM_PKTS; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++) {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    xil_printf("TX ch%d: BDs at 0x%08x, buffers at 0x%08x, %d sent\r\n",
               ch, TX_BD_BASE(ch), TX_BUF_BASE(ch), NUM_PKTS);
    return XST_SUCCESS;
}
```

### Cambio 7 — `wait_done()` que comprueba el canal de llegada

Reemplaza tu `wait_done()` completa por esta. Ahora cada paquete RX debe traer `TID = ch` (de qué canal TX salió) y `TDEST = ch - 1` (por dónde lo enrutó el MCDMA). Para no llenar la consola, TX ya no imprime una línea por descriptor.

```c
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

    while (done < expected) {
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0) {
            if (--timeout == 0) {
                xil_printf("%s ch%d: TIMEOUT, only %d/%d completed\r\n",
                           name, id, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n; i++) {
            u32 buf = XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
            u32 sts, len;

            if (chan->IsRxChan) {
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
                if (tid != (u32)id || tdest != (u32)(id - 1)) {
                    wrong_sb++;
                }
            } else {
                /* TX: only check the status, the RX lines say more */
                sts = XMcDma_TxBdGetSts(bd);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
                xil_printf("%s ch%d: BD error, status 0x%08x\r\n", name, id, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
            xil_printf("%s ch%d: BdChainFree failed\r\n", name, id);
            return XST_FAILURE;
        }
        done += n;
    }

    xil_printf("%s ch%d: %d/%d descriptors completed\r\n", name, id, done, expected);
    if (wrong_sb) {
        xil_printf("%s ch%d: %d packets with wrong TID/TDEST (expected TID %d TDEST %d)\r\n",
                   name, id, wrong_sb, id, id - 1);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
}
```

### Cambio 8 — `print_regs()` de los 4 canales

Reemplaza tu `print_regs()` completa por esta: registros comunes una vez y CR/SR de cada canal.

```c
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: MM2S CR 0x%08x SR 0x%08x | S2MM CR 0x%08x SR 0x%08x\r\n",
                   ch,
                   XMcdma_ReadReg(tx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(tx, XMCDMA_SR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off));
    }
}
```

### Cambio 9 — `check_data()` por canal

Reemplaza tu `check_data()` completa por esta:

```c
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

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

### Compilar y ejecutar

Igual que en la etapa 1, desde `Vitis/` en Git Bash:

```bash
xsct.bat -eval "setws .; app build -name mcdma_app"
xsct.bat run.tcl
```

### Qué esperar

Salida obtenida en la PYNQ-Z2 (XSA v0.0.1):

```
=== AXI MCDMA loopback, 4 channels (polling) ===
MCDMA at 0x43C00000: 4 TX channels, 4 RX channels, length width 23 bits
RX ch1: BDs at 0x10010000, buffers at 0x12000000, 8 armed
RX ch2: BDs at 0x10011000, buffers at 0x12010000, 8 armed
RX ch3: BDs at 0x10012000, buffers at 0x12020000, 8 armed
RX ch4: BDs at 0x10013000, buffers at 0x12030000, 8 armed
TX ch1: BDs at 0x10000000, buffers at 0x11000000, 8 sent
TX ch2: BDs at 0x10001000, buffers at 0x11010000, 8 sent
TX ch3: BDs at 0x10002000, buffers at 0x11020000, 8 sent
TX ch4: BDs at 0x10003000, buffers at 0x11030000, 8 sent
TX ch1: 8/8 descriptors completed
TX ch2: 8/8 descriptors completed
TX ch3: 8/8 descriptors completed
TX ch4: 8/8 descriptors completed
RX ch1 BD 0: buf 0x12000000, 1024 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 0
...
RX ch1 BD 7: buf 0x12001C00, 1024 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 7
RX ch1: 8/8 descriptors completed
RX ch2 BD 0: buf 0x12010000, 1024 bytes, status 0x8C000000, TID 2 TDEST 1 TUSER 0
...
RX ch2: 8/8 descriptors completed
RX ch3 BD 0: buf 0x12020000, 1024 bytes, status 0x8C000000, TID 3 TDEST 2 TUSER 0
...
RX ch3: 8/8 descriptors completed
RX ch4 BD 0: buf 0x12030000, 1024 bytes, status 0x8C000000, TID 4 TDEST 3 TUSER 0
...
RX ch4 BD 7: buf 0x12031C00, 1024 bytes, status 0x8C000000, TID 4 TDEST 3 TUSER 7
RX ch4: 8/8 descriptors completed
MM2S: CCR 0x00010001 CSR 0x00000002 CHEN 0x0000000F
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x0000000F
ch1: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
ch2: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
ch3: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
ch4: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
check_data ch1: 0 errors
check_data ch2: 0 errors
check_data ch3: 0 errors
check_data ch4: 0 errors
PASS: 4 channels x 8 packets of 1024 bytes, each on its own channel
```

Cómo leerla:

- En cada canal RX, **`TID` = canal** y **`TDEST` = canal − 1** en los 8 paquetes: cada paquete
  llegó al canal RX con el mismo número que el TX que lo envió, aunque los 4 compartieron el
  mismo stream.
- **`CHEN = 0xF`** en MM2S y S2MM: los 4 canales habilitados, un bit por canal. CR y SR son
  iguales en los 4 canales y a los del canal 1 en la etapa 1 (Fetch, coalescing 1, IOC marcado).
- Las líneas RX salen agrupadas por canal porque las leemos canal por canal **después** de que
  todo terminó; no dicen en qué orden pasaron los paquetes por el stream. Ese orden lo decide el
  scheduler WRR del MM2S y lo estudiamos en la etapa 4.

Pregunta para ti: si en el block design la FIFO **no** propagara `TDEST` (ancho 0), ¿qué
mostraría esta salida? ¿Qué canal RX recibiría los 32 paquetes y qué `TID` traerían?

Si falla:

| Síntoma | Causa probable |
|---|---|
| `RX chN: ... wrong TID/TDEST` | El paquete llegó por otro canal: revisa que la FIFO propague `TDEST` (4 bits) |
| `RX chN: TIMEOUT, only 0/8` en algunos canales | Esos paquetes se fueron a otro canal RX, o el RX de ese canal no arrancó (mira su bit en CHEN y el bit 0 de su CR) |
| `check_data chN` con errores y `CC` distinto de `N` en el dato | Datos de otro canal: el mismo problema de enrutado, visto en los datos |

### Checklist de la etapa 2

- [x] Compila sin warnings.
- [x] Los 4 canales TX y los 4 RX: 8/8 descriptores completados.
- [x] Cada canal RX recibe `TID` = canal y `TDEST` = canal − 1.
- [x] `CHEN = 0x0000000F` en MM2S y S2MM.
- [x] `check_data` con 0 errores en los 4 canales y `PASS`.

<details>
<summary><b>Archivo completo de referencia — etapa 2 (<code>main.c</code>)</b></summary>

```c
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
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_CHANS          4             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors per channel     */
#define NUM_PKTS           8             /* packets per channel         */
#define PKT_BYTES          1024
#define PKT_WORDS          (PKT_BYTES / 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)   /* per channel      */

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE     0x1000U       /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE    0x10000U      /* 8 KB used per channel       */
#define TX_BD_BASE(ch)     (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch)    (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT       10000000U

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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }

    /* 2. RX first, ALL channels: a packet whose TDEST points to an RX
          channel that is not ready cannot be written to memory */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 3. TX: each channel starts sending as soon as its ChanToHw runs.
          The MM2S scheduler (WRR) takes turns between the active channels
          on the single M_AXIS_MM2S stream. */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. Poll every channel until all its descriptors are completed */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (wait_done(XMcdma_GetMcdmaTxChan(&Mcdma, ch), NUM_PKTS, "TX")
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (wait_done(XMcdma_GetMcdmaRxChan(&Mcdma, ch), NUM_PKTS, "RX")
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
    }

    /* 5. Registers after the transfer: CHEN, Fetch, status per channel */
    print_regs(&Mcdma);

    /* 6. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    /* One descriptor per buffer */
    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW.
       A packet that lands on the wrong RX channel shows the wrong CC. */
    for (p = 0; p < NUM_PKTS; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++) {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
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

    while (done < expected) {
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

        if (n <= 0) {
            if (--timeout == 0) {
                xil_printf("%s ch%d: TIMEOUT, only %d/%d completed\r\n",
                           name, id, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n; i++) {
            u32 buf = XMcdma_BdRead(bd, XMCDMA_BD_BUFA_OFFSET);
            u32 sts, len;

            if (chan->IsRxChan) {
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
                if (tid != (u32)id || tdest != (u32)(id - 1)) {
                    wrong_sb++;
                }
            } else {
                /* TX: only check the status, the RX lines say more */
                sts = XMcDma_TxBdGetSts(bd);
            }

            if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
                !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
                xil_printf("%s ch%d: BD error, status 0x%08x\r\n", name, id, sts);
                return XST_FAILURE;
            }

            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
            xil_printf("%s ch%d: BdChainFree failed\r\n", name, id);
            return XST_FAILURE;
        }
        done += n;
    }

    xil_printf("%s ch%d: %d/%d descriptors completed\r\n", name, id, done, expected);
    if (wrong_sb) {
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

</details>

## 3.5 Etapa 3 — Interrupciones por canal y coalescing

Objetivo: la misma transferencia de la etapa 2 (4 canales × 8 paquetes), pero **sin polling**.
Cada canal y dirección tiene su propia línea de interrupción hacia el GIC:

| Canal | TX (MM2S) | RX (S2MM) |
|---|---|---|
| 1 | 61 | 65 |
| 2 | 62 | 66 |
| 3 | 63 | 67 |
| 4 | 64 | 68 |

Con **coalescing** = 4, cada canal interrumpe una vez cada 4 **paquetes** terminados: con 8
paquetes por canal esperamos **2 interrupciones por canal y dirección**, 16 en total.

Cómo se reparte el trabajo:

- **El driver pone el *handler***: `XMcdma_ChanIntrHandler(chan)` lee el SR del canal, lo
  reconoce (*ack*, baja la línea) y llama a los *callbacks* que registramos para ese canal con
  `XMcdma_ChanSetCallBack`: `chan_done()` si terminó paquetes (IOC) y `chan_error()` si hubo un
  error.
- **Nosotros conectamos cada línea del GIC** a ese *handler* pasando como argumento el puntero
  al canal (`XMcdma_ChanCtrl *`). Así, la línea 66 sabe que es el RX del canal 2 sin tener que
  preguntar nada.
- **`chan_done()`** hace lo que hacía `wait_done()`: `BdChainFromHW`, revisa estado y
  `TID`/`TDEST`, `BdChainFree`, y suma en contadores por canal. Sin `xil_printf`: un *handler*
  debe ser corto.
- **Por canal** (`chan_irq_enable()`), antes de arrancarlo: *callbacks*, coalescing en
  `CR[23:16]` y habilitación de **IOC** (bit 5) y **Err** (bit 7) en su CR.

Una diferencia con el proyecto SG: allí el GIC se configuró por **flanco** (`0x3`). Aquí usamos
**nivel alto** (`0x1`), que es lo que dice el `.hwh` de las líneas `introut` (`LEVEL_HIGH`): la
línea se queda arriba hasta que el *handler* reconoce el SR del canal, así no se pierde una
interrupción que llegue mientras se atiende otra.

Son 7 cambios sobre tu `main.c` de la etapa 2. `setup_rx()`/`setup_tx_and_send()` solo cambian
en una línea; `print_regs()` y `check_data()` no cambian.

### Cambio 1 — Cabecera del archivo

Reemplaza el comentario del principio del archivo por este:

```c
/*
 * AXI MCDMA - Stage 3: four channels, one interrupt per channel
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * Same transfer as stage 2, but the CPU no longer polls: each channel
 * and direction has its own interrupt line (GIC 61..64 TX, 65..68 RX).
 * With coalescing, a channel interrupts once every COALESCE_COUNT
 * packets; its handler collects the completed descriptors.
 */
```

### Cambio 2 — Includes

Agrega estas dos líneas debajo de `#include "xstatus.h"`:

```c
#include "xstatus.h"
#include "xscugic.h"
#include "xil_exception.h"
```

### Cambio 3 — Prototipos, interrupciones y contadores

Reemplaza los cinco prototipos por este bloque. Desaparece `wait_done()` (ya no hay polling) y aparecen los IDs del GIC, el coalescing, los contadores por canal y las funciones nuevas:

```c
static int setup_rx(XMcdma *dma, int ch);
static int setup_tx_and_send(XMcdma *dma, int ch);
static int check_data(int ch);
static void print_regs(XMcdma *dma);

/* ---------------------------------------------------------------------- */
/* Stage 3: one interrupt line per channel and direction                  */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID

/* GIC IDs from xparameters.h: index = channel (entry 0 unused) */
static const u16 TxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_MM2S_CH1_INTROUT_VEC_ID,     /* 61 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH2_INTROUT_VEC_ID,     /* 62 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH3_INTROUT_VEC_ID,     /* 63 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH4_INTROUT_VEC_ID };   /* 64 */
static const u16 RxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID,     /* 65 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH2_INTROUT_VEC_ID,     /* 66 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH3_INTROUT_VEC_ID,     /* 67 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH4_INTROUT_VEC_ID };   /* 68 */

/* Interrupt coalescing per channel: one interrupt every COALESCE_COUNT
   completed PACKETS (descriptors with EOF), 1..255 */
#define COALESCE_COUNT     4
/* Delay timer (1..255, the driver does not accept 0). Its interrupt
   stays disabled; see the experiment in the guide. */
#define COALESCE_DELAY     255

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
```

### Cambio 4 — Interrupciones del canal RX

En **`setup_rx()`**, reemplaza estas dos líneas (el comentario y `XMcdma_IntrDisable`):

```c
    /* Polling mode: no interrupts for this channel */
    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);
```

por esto:

```c
    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }
```

### Cambio 5 — Interrupciones del canal TX

En **`setup_tx_and_send()`**, reemplaza la línea `XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);` por lo mismo:

```c
    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }
```

### Cambio 6 — Nuevo `main()`

Reemplaza tu `main()` completo por este. Lo nuevo: configura el GIC **antes** de arrancar los canales y, en vez de `wait_done()`, espera a que los contadores que llenan los *handlers* lleguen a 8 en todos los canales. Después imprime cuántas interrupciones hizo cada canal.

```c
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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }

    /* 2. Interrupt controller BEFORE starting any channel */
    status = setup_intr(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_intr failed\r\n");
        return XST_FAILURE;
    }

    /* 3. RX first (all channels), then TX: same as stage 2 */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. The CPU is free now: the handlers count the completed descriptors */
    while (!all_done() && !dma_error) {
        if (--timeout == 0) {
            xil_printf("TIMEOUT:\r\n");
            for (ch = 1; ch <= NUM_CHANS; ch++) {
                xil_printf("  ch%d: TX %d/%d (%d IRQs), RX %d/%d (%d IRQs)\r\n",
                           ch, tx_done[ch], NUM_PKTS, tx_irqs[ch],
                           rx_done[ch], NUM_PKTS, rx_irqs[ch]);
            }
            return XST_FAILURE;
        }
    }
    if (dma_error) {
        xil_printf("ERROR: a channel reported an error\r\n");
        return XST_FAILURE;
    }

    /* 5. What each channel did */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d: TX %d BDs in %d IRQs | RX %d BDs in %d IRQs | "
                   "wrong TID/TDEST %d\r\n",
                   ch, tx_done[ch], tx_irqs[ch], rx_done[ch], rx_irqs[ch],
                   rx_bad_sb[ch]);
        if (rx_bad_sb[ch]) {
            failed++;
        }
    }

    /* 6. Registers: CR now has IOC/Err enabled and the coalescing value */
    print_regs(&Mcdma);

    /* 7. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
        xil_printf("FAIL: %d problem(s) found\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d channels x %d packets of %d bytes, by interrupts\r\n",
               NUM_CHANS, NUM_PKTS, PKT_BYTES);
    return XST_SUCCESS;
}
```

### Cambio 7 — `wait_done()` desaparece: GIC, *handlers* y contadores

Reemplaza tu `wait_done()` completa (con su comentario de cabecera) por este bloque de cinco funciones:

```c
/* ---------------------------------------------------------------------- */
/* GIC: connect the 8 MCDMA lines, one per channel and direction          */
/* ---------------------------------------------------------------------- */
static int setup_intr(XMcdma *dma)
{
    XScuGic_Config *cfg;
    int status;
    int ch;

    cfg = XScuGic_LookupConfig(INTC_DEVICE_ID);
    if (cfg == NULL) {
        return XST_FAILURE;
    }
    status = XScuGic_CfgInitialize(&Intc, cfg, cfg->CpuBaseAddress);
    if (status != XST_SUCCESS) {
        return XST_FAILURE;
    }

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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
        if (status != XST_SUCCESS) {
            return XST_FAILURE;
        }
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler, rx);
        if (status != XST_SUCCESS) {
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
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE_COUNT, COALESCE_DELAY)
        != XST_SUCCESS) {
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
    for (i = 0; i < n; i++) {
        u32 sts;

        if (chan->IsRxChan) {
            u32 sb = XMcDma_GetBdSbandStats(bd);
            u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
            u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;

            sts = XMcDma_BdGetSts(bd);
            if (tid != (u32)id || tdest != (u32)(id - 1)) {
                rx_bad_sb[id]++;
            }
        } else {
            sts = XMcDma_TxBdGetSts(bd);
        }
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
            dma_error = 1;
        }
        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);
    }

    /* No xil_printf here: the UART is slow, keep the handler short */
    if (chan->IsRxChan) {
        rx_done[id] += (n > 0) ? n : 0;
        rx_irqs[id]++;
    } else {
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (tx_done[ch] < NUM_PKTS || rx_done[ch] < NUM_PKTS) {
            return 0;
        }
    }
    return 1;
}
```

`volatile` es obligatorio en los contadores: los cambian los *handlers* "por detrás" de
`main()`; sin `volatile` el compilador puede dejar el `while` de espera leyendo un valor viejo
para siempre.

### Compilar y ejecutar

Igual que antes, desde `Vitis/` en Git Bash:

```bash
xsct.bat -eval "setws .; app build -name mcdma_app"
xsct.bat run.tcl
```

### Qué esperar

Salida obtenida en la PYNQ-Z2 (XSA v0.0.1):

```
=== AXI MCDMA loopback, 4 channels (interrupts) ===
MCDMA at 0x43C00000: 4 TX channels, 4 RX channels, length width 23 bits
GIC: ch1 TX IRQ 61, RX IRQ 65
GIC: ch2 TX IRQ 62, RX IRQ 66
GIC: ch3 TX IRQ 63, RX IRQ 67
GIC: ch4 TX IRQ 64, RX IRQ 68
Coalescing: 1 interrupt every 4 packets per channel
RX ch1: BDs at 0x10010000, buffers at 0x12000000, 8 armed
RX ch2: BDs at 0x10011000, buffers at 0x12010000, 8 armed
RX ch3: BDs at 0x10012000, buffers at 0x12020000, 8 armed
RX ch4: BDs at 0x10013000, buffers at 0x12030000, 8 armed
TX ch1: BDs at 0x10000000, buffers at 0x11000000, 8 sent
TX ch2: BDs at 0x10001000, buffers at 0x11010000, 8 sent
TX ch3: BDs at 0x10002000, buffers at 0x11020000, 8 sent
TX ch4: BDs at 0x10003000, buffers at 0x11030000, 8 sent
ch1: TX 8 BDs in 2 IRQs | RX 8 BDs in 2 IRQs | wrong TID/TDEST 0
ch2: TX 8 BDs in 2 IRQs | RX 8 BDs in 2 IRQs | wrong TID/TDEST 0
ch3: TX 8 BDs in 2 IRQs | RX 8 BDs in 2 IRQs | wrong TID/TDEST 0
ch4: TX 8 BDs in 2 IRQs | RX 8 BDs in 2 IRQs | wrong TID/TDEST 0
MM2S: CCR 0x00010001 CSR 0x00000002 CHEN 0x0000000F
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x0000000F
ch1: MM2S CR 0xFF0400A1 SR 0x00040041 | S2MM CR 0xFF0401A1 SR 0x00040141
ch2: MM2S CR 0xFF0400A1 SR 0x00040041 | S2MM CR 0xFF0401A1 SR 0x00040141
ch3: MM2S CR 0xFF0400A1 SR 0x00040041 | S2MM CR 0xFF0401A1 SR 0x00040141
ch4: MM2S CR 0xFF0400A1 SR 0x00040041 | S2MM CR 0xFF0401A1 SR 0x00040141
check_data ch1: 0 errors
check_data ch2: 0 errors
check_data ch3: 0 errors
check_data ch4: 0 errors
PASS: 4 channels x 8 packets of 1024 bytes, by interrupts
```

Cómo leerla:

- **`8 BDs in 2 IRQs`**: 8 paquetes / coalescing 4 = 2 interrupciones por canal y dirección.
  Si en algún canal ves `in 1 IRQs` también es correcto: el segundo grupo de 4 terminó antes de
  que el CPU atendiera la primera interrupción, el bit IOC del SR estaba aún arriba y el
  *handler* recogió los 8 de una vez.
- **El CR de cada canal** ahora se lee así: `0xFF` en `[31:24]` (delay), `0x04` en `[23:16]`
  (coalescing), `0xA1` = bit 7 **Err** + bit 5 **IOC** + bit 0 **Fetch**. En S2MM además el
  `0x01` de `[15:8]` (*packet drop*) que ya vimos.
- **El SR de cada canal** (`0x0004_0041`, `0x0004_0141` en S2MM): bit 5 **IOC = 0** porque el
  *handler* lo reconoció; `[23:16] = 0x04`, el contador de coalescing recargado al umbral; y
  bit 6 **Delay = 1**: el temporizador de delay **sí venció** después del último paquete y
  marcó su estado, pero no hubo interrupción porque su bit en el CR está apagado. Es justo lo
  que usa el experimento de abajo.
- **El CCR no cambió** (`0x0001_0001` / `0x0001_0101`) aunque el CR sí: sus bits altos no son
  una copia del CR del canal 1, como se podía pensar en la etapa 1.
- **`wrong TID/TDEST 0`** y **`check_data` 0 errores**: el enrutado sigue igual que en la etapa 2.

### Experimento: el coalescing cuenta paquetes

Lección del proyecto SG: el coalescing cuenta **paquetes** (descriptores con EOF). Si el umbral
es mayor que los paquetes que va a terminar el canal, la interrupción **nunca** llega.

1. Pon `#define COALESCE_COUNT 16` (cada canal solo termina 8). Ejecuta: debe salir `TIMEOUT`
   con todos los canales en `0/8 (0 IRQs)`, aunque los datos sí se transfirieron.
2. Ahora habilita también el **temporizador de delay** (bit 6 del CR). En `chan_irq_enable()`
   cambia la línea de `XMcdma_IntrEnable` por:

   ```c
       XMcdma_IntrEnable(chan, XMCDMA_IRQ_IOC_MASK | XMCDMA_IRQ_DELAY_MASK |
                               XMCDMA_IRQ_ERROR_MASK);
   ```

   El temporizador dispara una interrupción cuando pasa `COALESCE_DELAY` sin llegar más paquetes,
   aunque no se haya alcanzado el umbral: esperamos `8 BDs in 1 IRQs` en cada canal.
3. Vuelve a `COALESCE_COUNT 4` y a la línea original para cerrar la etapa.

Resultado en la PYNQ-Z2:

| Ejecución | Resultado | CR / SR del canal (MM2S) |
|---|---|---|
| A: `COALESCE_COUNT 16`, delay apagado | `TIMEOUT`, los 4 canales en `TX 0/8 (0 IRQs), RX 0/8 (0 IRQs)` | — |
| B: `COALESCE_COUNT 16` + `XMCDMA_IRQ_DELAY_MASK` | `8 BDs in 1 IRQs` en todos los canales y direcciones, `PASS` | CR `0xFF1000E1`, SR `0x00100001` |

- En A los datos se transfirieron, pero ningún canal llegó a 16 paquetes: sin delay, nadie avisa.
- En B la única interrupción de cada canal la dio el **temporizador**: CR `0xE1` = Err + Delay + IOC
  + Fetch, y `0x10` = 16 en `[23:16]`. En el SR el bit 6 (Delay) ya está a 0 porque esta vez sí
  fue la causa de la interrupción y el *handler* lo reconoció (en la etapa 3 normal se quedaba
  en 1).

Si falla:

| Síntoma | Causa probable |
|---|---|
| `TIMEOUT` con todo en `0/8 (0 IRQs)` y `COALESCE_COUNT` ≤ 8 | Las IRQ no llegan al CPU: revisa `Xil_ExceptionEnable`, los IDs del GIC (Concat en el orden del Paso 6) |
| Se cuelga sin imprimir nada después de `TX ch1` | Un *callback* sin registrar: `XMcdma_ChanIntrHandler` llama a `DoneHandler`/`ErrorHandler` sin comprobar que existan |
| `ERROR: a channel reported an error` | Error de DMA en un descriptor: igual que en las etapas 1–2, dirección fuera de la DDR |

### Checklist de la etapa 3

- [x] Compila sin warnings.
- [x] Los 4 canales: TX y RX con 8 BDs, sin `TIMEOUT` ni errores.
- [x] 2 IRQs por canal y dirección con `COALESCE_COUNT 4` (o 1 en algún canal, ver arriba).
- [x] CR de los canales con IOC + Err habilitados y el coalescing en `[23:16]`.
- [x] Experimento: `COALESCE_COUNT 16` da `TIMEOUT`; con el delay habilitado vuelve a completar.
- [x] `check_data` con 0 errores y `PASS`.

<details>
<summary><b>Archivo completo de referencia — etapa 3 (<code>main.c</code>)</b></summary>

```c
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
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_CHANS          4             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors per channel     */
#define NUM_PKTS           8             /* packets per channel         */
#define PKT_BYTES          1024
#define PKT_WORDS          (PKT_BYTES / 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)   /* per channel      */

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE     0x1000U       /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE    0x10000U      /* 8 KB used per channel       */
#define TX_BD_BASE(ch)     (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch)    (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT       10000000U

static XMcdma Mcdma;

static int setup_rx(XMcdma *dma, int ch);
static int setup_tx_and_send(XMcdma *dma, int ch);
static int check_data(int ch);
static void print_regs(XMcdma *dma);

/* ---------------------------------------------------------------------- */
/* Stage 3: one interrupt line per channel and direction                  */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID

/* GIC IDs from xparameters.h: index = channel (entry 0 unused) */
static const u16 TxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_MM2S_CH1_INTROUT_VEC_ID,     /* 61 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH2_INTROUT_VEC_ID,     /* 62 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH3_INTROUT_VEC_ID,     /* 63 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH4_INTROUT_VEC_ID };   /* 64 */
static const u16 RxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID,     /* 65 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH2_INTROUT_VEC_ID,     /* 66 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH3_INTROUT_VEC_ID,     /* 67 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH4_INTROUT_VEC_ID };   /* 68 */

/* Interrupt coalescing per channel: one interrupt every COALESCE_COUNT
   completed PACKETS (descriptors with EOF), 1..255 */
#define COALESCE_COUNT     4
/* Delay timer (1..255, the driver does not accept 0). Its interrupt
   stays disabled; see the experiment in the guide. */
#define COALESCE_DELAY     255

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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }

    /* 2. Interrupt controller BEFORE starting any channel */
    status = setup_intr(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_intr failed\r\n");
        return XST_FAILURE;
    }

    /* 3. RX first (all channels), then TX: same as stage 2 */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_tx_and_send(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_tx_and_send ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 4. The CPU is free now: the handlers count the completed descriptors */
    while (!all_done() && !dma_error) {
        if (--timeout == 0) {
            xil_printf("TIMEOUT:\r\n");
            for (ch = 1; ch <= NUM_CHANS; ch++) {
                xil_printf("  ch%d: TX %d/%d (%d IRQs), RX %d/%d (%d IRQs)\r\n",
                           ch, tx_done[ch], NUM_PKTS, tx_irqs[ch],
                           rx_done[ch], NUM_PKTS, rx_irqs[ch]);
            }
            return XST_FAILURE;
        }
    }
    if (dma_error) {
        xil_printf("ERROR: a channel reported an error\r\n");
        return XST_FAILURE;
    }

    /* 5. What each channel did */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d: TX %d BDs in %d IRQs | RX %d BDs in %d IRQs | "
                   "wrong TID/TDEST %d\r\n",
                   ch, tx_done[ch], tx_irqs[ch], rx_done[ch], rx_irqs[ch],
                   rx_bad_sb[ch]);
        if (rx_bad_sb[ch]) {
            failed++;
        }
    }

    /* 6. Registers: CR now has IOC/Err enabled and the coalescing value */
    print_regs(&Mcdma);

    /* 7. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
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
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* This channel's own chain of BDS_PER_CHAN descriptors */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    /* One descriptor per buffer */
    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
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
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    status = XMcDma_ChanBdCreate(chan, TX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW.
       A packet that lands on the wrong RX channel shows the wrong CC. */
    for (p = 0; p < NUM_PKTS; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), TOTAL_BYTES);

    for (p = 0; p < NUM_PKTS; p++) {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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
    if (status != XST_SUCCESS) {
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
    if (cfg == NULL) {
        return XST_FAILURE;
    }
    status = XScuGic_CfgInitialize(&Intc, cfg, cfg->CpuBaseAddress);
    if (status != XST_SUCCESS) {
        return XST_FAILURE;
    }

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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
        if (status != XST_SUCCESS) {
            return XST_FAILURE;
        }
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler, rx);
        if (status != XST_SUCCESS) {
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
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE_COUNT, COALESCE_DELAY)
        != XST_SUCCESS) {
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
    for (i = 0; i < n; i++) {
        u32 sts;

        if (chan->IsRxChan) {
            u32 sb = XMcDma_GetBdSbandStats(bd);
            u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
            u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;

            sts = XMcDma_BdGetSts(bd);
            if (tid != (u32)id || tdest != (u32)(id - 1)) {
                rx_bad_sb[id]++;
            }
        } else {
            sts = XMcDma_TxBdGetSts(bd);
        }
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
            dma_error = 1;
        }
        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);
    }

    /* No xil_printf here: the UART is slow, keep the handler short */
    if (chan->IsRxChan) {
        rx_done[id] += (n > 0) ? n : 0;
        rx_irqs[id]++;
    } else {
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (tx_done[ch] < NUM_PKTS || rx_done[ch] < NUM_PKTS) {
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

</details>

## 3.6 Etapa 4 — El scheduler WRR y la carga desigual

Objetivo: ver **quién decide el orden** en que los 4 canales TX comparten el único stream
`M_AXIS_MM2S`, y qué pasa cuando un canal tiene mucho más trabajo que los demás.

En las etapas 2 y 3 los 4 canales funcionaban, pero no veíamos en qué orden salían los
paquetes. Hay un solo stream de salida, así que en cada momento solo **un** canal TX puede
estar enviando. Eso lo decide el **scheduler** del MM2S. En nuestro IP es **WRR** (*Weighted
Round Robin*, `C_MM2S_SCHEDULER = 2` en el `.hwh`). Las reglas salen del HDL del IP
(`axi_mcdma_mm2s_wrr`):

- Cada canal tiene un **peso** de 1 a 15, en el registro común `TX_WRR` (offset `0x18` del
  MM2S): 4 bits por canal, el canal 1 en `[3:0]`. Tras el reset vale `0x1111_1111` (peso 1 en
  todos).
- Al empezar cada **ronda**, el scheduler carga los pesos. Recorre los canales en orden
  (1, 2, 3, 4) y deja que cada uno envíe **tantos paquetes seguidos como su peso**. Cada SOF
  resta 1.
- Cuando ningún canal tiene peso, la ronda termina, recarga los pesos y empieza otra.
- Un canal sin descriptores pendientes **pierde** su turno. Además, solo entran a la ronda los
  canales que **ya estaban activos** cuando empezó.
- La unidad es el **paquete**, no el byte: un paquete de 16 KB y uno de 64 B valen lo mismo.
  Es la misma lección del coalescing.

¿Cómo lo vemos? La FIFO del loopback conserva el orden. Así que **el orden en que terminan los
paquetes en S2MM es el orden que eligió el scheduler**. Con coalescing = 1, el *handler* RX corre
una vez por paquete y anota tres cosas:
- el canal,
- el número de paquete (viene en `TUSER`),
- el tiempo, con el temporizador global del Cortex-A9 (`XTime_GetTime`, 325 MHz).

Para que el orden se note, los paquetes son de **16 KB**. A 4 bytes por ciclo a 100 MHz, cada
uno ocupa el stream unos **41 µs**, mucho más que lo que tarda el *handler*.

El experimento se controla con **dos tablas** que vas a editar:

```c
static const u8 Weight[NUM_CHANS + 1]   = { 0,  1, 1, 1, 1 };   /* peso WRR, 1..15 */
static const int NumPkts[NUM_CHANS + 1] = { 0,  8, 8, 8, 8 };   /* carga, 1..16    */
```

Otro cambio de estructura: las 4 cadenas TX se **preparan primero** (llenar 16 KB por paquete
tarda) y se **arrancan después, seguidas**, para que los canales compitan desde el mismo
momento. Por eso `setup_tx_and_send()` se divide: `prepare_tx()` arma la cadena y `main()` hace
los `XMcDma_ChanToHw`.

Son 12 cambios sobre tu `main.c` de la etapa 3:
- los 6 primeros son bloques cortos;
- los 6 últimos reemplazan funciones completas: `main()`, `setup_rx()`,
  `setup_tx_and_send()` → `prepare_tx()`, `chan_done()`, `all_done()` y `check_data()`.

`setup_intr()`, `chan_irq_enable()`, `chan_error()` y `print_regs()` no cambian.

### Cambio 1 — Cabecera del archivo

Reemplaza el comentario del principio del archivo por este:

```c
/*
 * AXI MCDMA - Stage 4: the MM2S scheduler (WRR) and uneven load
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * The four TX channels compete for the single M_AXIS_MM2S stream. The
 * WRR scheduler lets a channel send Weight[ch] packets in a row, then
 * moves to the next one. The FIFO keeps the order, so the order in which
 * the RX channels finish their packets is the order chosen by the
 * scheduler: the RX handler logs it (channel, packet, time).
 */
```

### Cambio 2 — Include del temporizador global

Agrega esta línea debajo de `#include "xil_exception.h"`:

```c
#include "xil_exception.h"
#include "xtime_l.h"
```

### Cambio 3 — Tamaños: paquetes de 16 KB y hasta 16 por canal

Reemplaza el bloque desde `#define NUM_CHANS` hasta `#define RX_BUF_BASE(ch) ...` (incluido) por este. Desaparecen `NUM_PKTS` y `TOTAL_BYTES`: el número de paquetes ahora es por canal (tabla `NumPkts[]`, cambio 6):

```c
#define NUM_CHANS          4             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors per channel     */
#define MAX_PKTS           BDS_PER_CHAN  /* packets per channel, max    */
#define PKT_BYTES          (16 * 1024)   /* 16 KB: ~40 us on the stream */
#define PKT_WORDS          (PKT_BYTES / 4)

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE     0x1000U       /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE    0x100000U     /* up to 16 x 16 KB = 256 KB   */
#define TX_BD_BASE(ch)     (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch)    (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
```

### Cambio 4 — Prototipo: preparar TX sin arrancar

En los prototipos, reemplaza la línea de `setup_tx_and_send` por esta:

```c
static int prepare_tx(XMcdma *dma, int ch);
```

### Cambio 5 — Coalescing = 1

Reemplaza la definición de `COALESCE_COUNT` (con su comentario) por esta:

```c
/* Interrupt coalescing per channel, 1..255 packets.
   Stage 4: 1, so the RX handler runs once per packet and can log the
   order in which the packets crossed the stream. */
#define COALESCE_COUNT     1
```

### Cambio 6 — Tablas del experimento y registro de llegadas

Agrega este bloque debajo de `static int all_done(void);` (el último prototipo de la etapa 3). **Las dos tablas son las que vas a editar** en los experimentos:

```c
static int all_done(void);

/* ---------------------------------------------------------------------- */
/* Stage 4: scheduler experiment. EDIT THESE TWO TABLES.                  */
/* ---------------------------------------------------------------------- */
/* MM2S WRR weight per channel (1..15): how many packets a channel may
   send in a row before the scheduler moves to the next channel */
static const u8 Weight[NUM_CHANS + 1]   = { 0,  1, 1, 1, 1 };
/* Packets per channel (1..MAX_PKTS): the load of each channel */
static const int NumPkts[NUM_CHANS + 1] = { 0,  8, 8, 8, 8 };

/* Arrival log, filled by the RX handler: one entry per packet */
#define LOG_SIZE           (NUM_CHANS * MAX_PKTS)
static volatile u8  log_ch[LOG_SIZE];
static volatile u16 log_pkt[LOG_SIZE];     /* TUSER = packet number      */
static volatile u32 log_ticks[LOG_SIZE];   /* global timer, since start  */
static volatile int log_n = 0;
static XTime t_start;

static void print_trace(void);
```

### Cambio 7 — Nuevo `main()`

Reemplaza tu `main()` completo por este. Lo nuevo: programa los pesos del WRR, prepara las 4 cadenas TX **sin arrancarlas** y luego arranca los 4 canales seguidos, para que compitan desde el mismo instante. Al final imprime el orden de llegada.

```c
int main(void)
{
    XMcdma_Config *cfg;
    UINTPTR base;
    u32 timeout = POLL_TIMEOUT;
    int status;
    int ch;
    int total = 0;
    int failed = 0;

    xil_printf("\r\n=== AXI MCDMA: WRR scheduler, %d channels ===\r\n", NUM_CHANS);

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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }
    base = cfg->BaseAddress;

    /* Check the experiment tables */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (Weight[ch] < 1 || Weight[ch] > 15 ||
            NumPkts[ch] < 1 || NumPkts[ch] > MAX_PKTS) {
            xil_printf("ERROR: ch%d: weight must be 1..15 and packets 1..%d\r\n",
                       ch, MAX_PKTS);
            return XST_FAILURE;
        }
        total += NumPkts[ch];
    }

    /* 2. Interrupt controller BEFORE starting any channel */
    status = setup_intr(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_intr failed\r\n");
        return XST_FAILURE;
    }

    /* 3. WRR weights: MM2S register 0x18, 4 bits per channel (ch1 = [3:0]) */
    xil_printf("TX_WRR after reset: 0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_TX_WRR_REG_OFFSET));
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (XMCdma_SetChan_Weight(XMcdma_GetMcdmaTxChan(&Mcdma, ch), Weight[ch])
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
        xil_printf("ch%d: weight %d, %d packets of %d bytes\r\n",
                   ch, Weight[ch], NumPkts[ch], PKT_BYTES);
    }
    xil_printf("TX_WRR programmed:  0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_TX_WRR_REG_OFFSET));

    /* 4. RX first (all channels) */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 5. Prepare the 4 TX chains WITHOUT starting them: filling 16 KB
          buffers takes much longer than sending a packet, and we want the
          4 channels to compete from the same moment */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (prepare_tx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: prepare_tx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 6. Start the 4 TX channels back to back (a few us apart) */
    XTime_GetTime(&t_start);
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (XMcDma_ChanToHw(XMcdma_GetMcdmaTxChan(&Mcdma, ch)) != XST_SUCCESS) {
            xil_printf("ERROR: TX ch%d ChanToHw failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 7. Wait for the handlers */
    while (!all_done() && !dma_error) {
        if (--timeout == 0) {
            xil_printf("TIMEOUT:\r\n");
            for (ch = 1; ch <= NUM_CHANS; ch++) {
                xil_printf("  ch%d: TX %d/%d (%d IRQs), RX %d/%d (%d IRQs)\r\n",
                           ch, tx_done[ch], NumPkts[ch], tx_irqs[ch],
                           rx_done[ch], NumPkts[ch], rx_irqs[ch]);
            }
            return XST_FAILURE;
        }
    }
    if (dma_error) {
        xil_printf("ERROR: a channel reported an error\r\n");
        return XST_FAILURE;
    }

    /* 8. What each channel did, and in which order the packets arrived */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d: TX %d BDs in %d IRQs | RX %d BDs in %d IRQs | "
                   "wrong TID/TDEST %d\r\n",
                   ch, tx_done[ch], tx_irqs[ch], rx_done[ch], rx_irqs[ch],
                   rx_bad_sb[ch]);
        if (rx_bad_sb[ch]) {
            failed++;
        }
    }
    print_trace();
    print_regs(&Mcdma);

    /* 9. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
        xil_printf("FAIL: %d problem(s) found\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d packets on %d channels\r\n", total, NUM_CHANS);
    return XST_SUCCESS;
}
```

### Cambio 8 — `setup_rx()` con paquetes por canal

Reemplaza tu `setup_rx()` completa por esta: usa `NumPkts[ch]` en vez de `NUM_PKTS` y ya no imprime nada (con paquetes de 16 KB el canal 1 empezaría a llegar mientras se imprime).

```c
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
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* This channel's own chain of BDS_PER_CHAN descriptors */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NumPkts[ch] * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    /* One descriptor per buffer */
    for (i = 0; i < NumPkts[ch]; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
}
```

### Cambio 9 — `setup_tx_and_send()` pasa a ser `prepare_tx()`

Reemplaza tu `setup_tx_and_send()` completa por esta `prepare_tx()`: es lo mismo, con `NumPkts[ch]`, pero **sin** `XMcDma_ChanToHw` al final.

```c
/* ---------------------------------------------------------------------- */
/* TX (MM2S) channel ch: build the chain, but do NOT start it             */
/* ---------------------------------------------------------------------- */
static int prepare_tx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaTxChan(dma, ch);
    XMcdma_Bd *bd;
    UINTPTR buf = TX_BUF_BASE(ch);
    u32 *tx = (u32 *)TX_BUF_BASE(ch);
    int status;
    int p, w;

    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    status = XMcDma_ChanBdCreate(chan, TX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW
       (only the low 16 bits of w fit: 16 KB = 4096 words) */
    for (p = 0; p < NumPkts[ch]; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    for (p = 0; p < NumPkts[ch]; p++) {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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

    /* No XMcDma_ChanToHw here: main() starts the 4 channels together */
    return XST_SUCCESS;
}
```

### Cambio 10 — `chan_done()` registra cada llegada

Reemplaza tu `chan_done()` completa por esta: en RX, además de revisar el paquete, anota canal, número de paquete (`TUSER`) y tiempo.

```c
/* ---------------------------------------------------------------------- */
/* Done handler (interrupt context): collect the completed descriptors    */
/* ---------------------------------------------------------------------- */
static void chan_done(void *ref)
{
    XMcdma_ChanCtrl *chan = (XMcdma_ChanCtrl *)ref;
    int id = chan->Chan_id;
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    XTime now;
    int n;
    int i;

    XTime_GetTime(&now);
    n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

    bd = bd_first;
    for (i = 0; i < n; i++) {
        u32 sts;

        if (chan->IsRxChan) {
            u32 sb = XMcDma_GetBdSbandStats(bd);
            u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
            u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
            u32 tuser = sb & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

            sts = XMcDma_BdGetSts(bd);
            if (tid != (u32)id || tdest != (u32)(id - 1)) {
                rx_bad_sb[id]++;
            }

            /* Stage 4: log the arrival (channel, packet, time) */
            if (log_n < LOG_SIZE) {
                log_ch[log_n] = (u8)id;
                log_pkt[log_n] = (u16)tuser;
                log_ticks[log_n] = (u32)(now - t_start);
                log_n++;
            }
        } else {
            sts = XMcDma_TxBdGetSts(bd);
        }
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
            dma_error = 1;
        }
        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);
    }

    /* No xil_printf here: the UART is slow, keep the handler short */
    if (chan->IsRxChan) {
        rx_done[id] += (n > 0) ? n : 0;
        rx_irqs[id]++;
    } else {
        tx_done[id] += (n > 0) ? n : 0;
        tx_irqs[id]++;
    }
}
```

### Cambio 11 — `all_done()` por canal y `print_trace()`

Reemplaza tu `all_done()` completa por este bloque (la misma función con `NumPkts[ch]`, y dos funciones nuevas para imprimir el orden):

```c
/* ---------------------------------------------------------------------- */
/* Have all channels completed all their descriptors?                     */
/* ---------------------------------------------------------------------- */
static int all_done(void)
{
    int ch;

    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (tx_done[ch] < NumPkts[ch] || rx_done[ch] < NumPkts[ch]) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Stage 4: order and time in which the packets arrived at S2MM           */
/* ---------------------------------------------------------------------- */
static u32 ticks_to_us(u32 ticks)
{
    return (u32)(((u64)ticks * 1000000U) / COUNTS_PER_SECOND);
}

static void print_trace(void)
{
    u32 last_us[NUM_CHANS + 1] = { 0 };
    int i;
    int ch;

    xil_printf("Arrival order at S2MM (channel of each packet):\r\n ");
    for (i = 0; i < log_n; i++) {
        xil_printf(" %d", log_ch[i]);
    }
    xil_printf("\r\n");

    for (i = 0; i < log_n; i++) {
        u32 us = ticks_to_us(log_ticks[i]);

        xil_printf("  #%d: ch%d pkt %d at %d us\r\n",
                   i + 1, log_ch[i], log_pkt[i], us);
        last_us[log_ch[i]] = us;
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d finished at %d us\r\n", ch, last_us[ch]);
    }
}
```

### Cambio 12 — `check_data()` con paquetes por canal

Reemplaza tu `check_data()` completa por esta:

```c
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
    Xil_DCacheInvalidateRange(RX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    for (i = 0; i < NumPkts[ch] * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

Como tus llaves están en estilo Allman, los cambios 7 a 12 son funciones enteras: borra la
tuya completa (desde su comentario de cabecera hasta la `}` final) y pega la nueva.

### Compilar y ejecutar

Igual que antes, desde `Vitis/` en Git Bash:

```bash
xsct.bat -eval "setws .; app build -name mcdma_app"
xsct.bat run.tcl
```

### Qué esperar

Salida obtenida en la PYNQ-Z2 con las tablas por defecto (experimento A: peso 1 en todos,
8 paquetes por canal). Se recortaron líneas del registro de llegadas:

```
=== AXI MCDMA: WRR scheduler, 4 channels ===
GIC: ch1 TX IRQ 61, RX IRQ 65
GIC: ch2 TX IRQ 62, RX IRQ 66
GIC: ch3 TX IRQ 63, RX IRQ 67
GIC: ch4 TX IRQ 64, RX IRQ 68
Coalescing: 1 interrupt every 1 packets per channel
TX_WRR after reset: 0x11111111
ch1: weight 1, 8 packets of 16384 bytes
ch2: weight 1, 8 packets of 16384 bytes
ch3: weight 1, 8 packets of 16384 bytes
ch4: weight 1, 8 packets of 16384 bytes
TX_WRR programmed:  0x11111111
ch1: TX 8 BDs in 8 IRQs | RX 8 BDs in 8 IRQs | wrong TID/TDEST 0
ch2: TX 8 BDs in 8 IRQs | RX 8 BDs in 8 IRQs | wrong TID/TDEST 0
ch3: TX 8 BDs in 8 IRQs | RX 8 BDs in 8 IRQs | wrong TID/TDEST 0
ch4: TX 8 BDs in 8 IRQs | RX 8 BDs in 8 IRQs | wrong TID/TDEST 0
Arrival order at S2MM (channel of each packet):
  1 1 1 1 2 3 4 1 2 3 4 1 2 3 4 1 2 3 4 1 2 3 4 2 3 4 2 3 4 2 3 4
  #1: ch1 pkt 0 at 64 us
  #2: ch1 pkt 1 at 115 us
  #3: ch1 pkt 2 at 169 us
  #4: ch1 pkt 3 at 222 us
  #5: ch2 pkt 0 at 275 us
  #6: ch3 pkt 0 at 328 us
  #7: ch4 pkt 0 at 382 us
  #8: ch1 pkt 4 at 435 us
  ...
  #20: ch1 pkt 7 at 1080 us
  #21: ch2 pkt 4 at 1136 us
  ...
  #32: ch4 pkt 7 at 1725 us
ch1 finished at 1080 us
ch2 finished at 1617 us
ch3 finished at 1670 us
ch4 finished at 1725 us
MM2S: CCR 0x00010001 CSR 0x00000002 CHEN 0x0000000F
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x0000000F
ch1: MM2S CR 0xFF0100A1 SR 0x00010041 | S2MM CR 0xFF0101A1 SR 0x00010141
ch2: MM2S CR 0xFF0100A1 SR 0x00010041 | S2MM CR 0xFF0101A1 SR 0x00010141
ch3: MM2S CR 0xFF0100A1 SR 0x00010041 | S2MM CR 0xFF0101A1 SR 0x00010141
ch4: MM2S CR 0xFF0100A1 SR 0x00010041 | S2MM CR 0xFF0101A1 SR 0x00010141
check_data ch1: 0 errors
check_data ch2: 0 errors
check_data ch3: 0 errors
check_data ch4: 0 errors
PASS: 32 packets on 4 channels
```

Cómo leerla:

- **Del paquete 5 al 23 es *round robin* puro, `1 2 3 4`**: con peso 1, cada canal envía un
  paquete y le pasa el turno al siguiente.
- **El comienzo es `1 1 1 1`**: el canal 1 envió **4 paquetes solo** antes de que entraran los
  demás. Yo predije como mucho `1 1`, y la diferencia enseña algo.
  - El scheduler **no decide cuando salen los datos, sino cuando se lee el descriptor**: el HDL
    avanza con `mm2s_new_curdesc_wren`.
  - El motor SG lee descriptores **por delante** de los datos y deja los comandos en cola.
  - Mientras el CPU arrancaba los canales 2–4 (unos µs), el canal 1 estaba solo. Cada ronda
    suya duraba lo que tarda leer un descriptor, mucho menos que un paquete de 16 KB, así que
    alcanzó a encolar 4 paquetes.
  - Esta explicación es la más probable según el HDL; no la medimos por separado. El 4 **no** es
    una profundidad fija de cola: en el experimento B el canal 1 alcanzó a sacar sus 8 paquetes
    solo (ver abajo).
- **El final es `2 3 4 2 3 4 …`**: el canal 1 terminó antes (1080 µs) porque arrancó con 3
  paquetes de ventaja. Un canal sin descriptores pierde su turno, y los otros tres se reparten
  el stream.
- **Unos 53 µs por paquete, no 41**: 16384 B / 53,5 µs ≈ **306 MB/s**, un 77 % del teórico del
  stream (400 MB/s). El stream no es el cuello de botella. Lo es la memoria: el MM2S lee y el
  S2MM escribe a la vez por HP0, en ráfagas de 16 × 4 B = 64 B, cada una con la latencia de la
  DDR.
- **`8 BDs in 8 IRQs`** y **CR `0xFF0100A1`** (coalescing `0x01`): una interrupción por paquete.
  El SR `0x0001_0041` tiene otra vez el bit 6 (Delay) en 1, como en la etapa 3.
- **`TX_WRR` = `0x11111111`** tras el reset, como dice el HDL (peso 1 en los 8 canales posibles).

### Experimentos

Cambia solo las dos tablas, compila y ejecuta. Anota el orden y el tiempo en que termina cada
canal:

| # | `Weight` (ch1..4) | `NumPkts` (ch1..4) | Orden esperado | Qué enseña |
|---|---|---|---|---|
| A | 1, 1, 1, 1 | 8, 8, 8, 8 | `1 2 3 4 1 2 3 4 …` | La referencia: reparto equitativo |
| B | 4, 1, 1, 1 | 8, 8, 8, 8 | `1 1 1 1 2 3 4 1 1 1 1 2 3 4 2 3 4 …` (el arranque puede alargar la primera ráfaga, como en A) | El peso da ancho de banda: el canal 1 termina hacia la mitad, los demás al final |
| C | 1, 1, 1, 1 | 16, 2, 2, 2 | `1 2 3 4 1 2 3 4 1 1 1 …` | Carga desigual con pesos iguales: los canales pequeños no esperan al grande, terminan en los primeros ~8 paquetes |
| D | 15, 1, 1, 1 | 16, 2, 2, 2 | `1` ×15, `2 3 4 1 2 3 4` | El costo de un peso alto: los canales pequeños esperan ~15 × 41 µs antes de su primer paquete |

Lo que deberían mostrar juntos:
- **B frente a A**: el peso reparte el **ancho de banda**. El canal 1 recibe 4 de cada 7
  paquetes mientras compite.
- **D frente a C**: el peso alto empeora la **latencia** de los demás.
- En el ADC de la iteración 2 esto equivale a dar prioridad a un canal rápido sin dejar
  "hambrientos" a los lentos.

Resultado de B en la PYNQ-Z2 (`TX_WRR programmed: 0x11111114`, `PASS`, 0 errores):

```
Arrival order at S2MM (channel of each packet):
  1 1 1 1 1 1 1 1 2 3 4 2 3 4 2 3 4 2 3 4 2 3 4 2 3 4 2 3 4 2 3 4
ch1 finished at 444 us
ch2 finished at 1626 us
ch3 finished at 1680 us
ch4 finished at 1734 us
```

- El canal 1 envió sus **8 paquetes solo**: con peso 4, dos rondas en las que solo él estaba
  activo le bastaron para agotar su cadena antes de que entraran los canales 2–4. Termina en
  444 µs (en A, 1080 µs): el peso sí le dio el ancho de banda, pero no vemos ráfagas `1 1 1 1`
  intercaladas con `2 3 4`.
- La ventaja de arranque (A: 4 paquetes, B: 8) **no es una cola fija de 4**: crece con el peso,
  como si el canal 1 tuviera unas pocas **rondas** a solas mientras el CPU arranca los demás.
- Para ver el intercalado de verdad, el canal 1 necesita más paquetes que esa ventaja:
  experimento **B2**.

| # | `Weight` (ch1..4) | `NumPkts` (ch1..4) | Orden esperado | Qué enseña |
|---|---|---|---|---|
| B2 | 4, 1, 1, 1 | 16, 16, 16, 16 | `1` ×(≈8), luego `2 3 4 1 1 1 1 2 3 4 …` hasta agotar el canal 1, luego `2 3 4 …` | Las ráfagas de 4 del WRR, ya sin el efecto de arranque |

Resultado de B2 en la PYNQ-Z2 (`PASS: 64 packets`, 0 errores):

```
Arrival order at S2MM (channel of each packet):
  1 1 1 1 1 1 1 1 2 3 4 1 1 1 1 2 3 4 1 1 1 1 2 3 4 2 3 4 2 3 4 ... 2 3 4
ch1 finished at 1187 us
ch2 finished at 3334 us
ch3 finished at 3388 us
ch4 finished at 3441 us
```

- Tras la ventaja de arranque (8 paquetes, igual que en B), aparece el WRR de manual:
  **`2 3 4 1 1 1 1`**. Mientras los 4 canales compiten, el canal 1 recibe 4 de cada 7 paquetes
  (57 % del stream) y cada uno de los otros 1 de cada 7 (14 %).
- Cuando el canal 1 se queda sin descriptores (paquete 22), pierde su turno y los otros tres
  vuelven al *round robin* `2 3 4`.
- El ritmo total no cambia (~53 µs por paquete): el scheduler **reparte** el ancho de banda,
  no lo aumenta.

C y D quedan como ejercicio opcional. Con eso cerramos la etapa. Al final vuelve a las
tablas de A.

Si falla:

| Síntoma | Causa probable |
|---|---|
| `ERROR: ch1: weight must be 1..15 and packets 1..16` | Un valor fuera de rango en las tablas (el peso 0 lo rechaza también el driver) |
| `TIMEOUT` con algún canal a medias | Un canal RX sin descriptores suficientes: `NumPkts` es el mismo para TX y RX, revisa que no lo cambiaste a mano en `setup_rx()` |
| El orden es siempre el mismo aunque cambies `Weight` | `TX_WRR programmed` no cambió: `XMCdma_SetChan_Weight` se llamó con un canal RX, o antes de `CfgInitialize` (que resetea el IP) |
| `check_data` con errores en las palabras altas | Patrón: `0xCCPPWWWW` lleva canal, paquete y palabra; mira qué campo no coincide |

### Checklist de la etapa 4

- [x] Compila sin warnings.
- [x] `TX_WRR` tras el reset es `0x11111111` y cambia con `Weight`.
- [x] Experimento A: *round robin* `1 2 3 4 …` tras un arranque `1 1 1 1` del canal 1; ~53 µs por paquete.
- [x] Experimento B (peso 4 en el canal 1): termina en 444 µs, pero sus 8 paquetes salen en el arranque.
- [x] Experimento B2 (16 paquetes por canal): ráfagas `1 1 1 1` intercaladas con `2 3 4`, el canal 1 con 4 de cada 7 paquetes.
- [ ] (Opcional) C y D: carga desigual con pesos iguales y con peso 15.
- [x] `check_data` con 0 errores y `PASS`.

<details>
<summary><b>Archivo completo de referencia — etapa 4 (<code>main.c</code>)</b></summary>

```c
/*
 * AXI MCDMA - Stage 4: the MM2S scheduler (WRR) and uneven load
 *
 * MM2S ch1..4 -> AXI4-Stream Data FIFO -> S2MM ch1..4
 * The four TX channels compete for the single M_AXIS_MM2S stream. The
 * WRR scheduler lets a channel send Weight[ch] packets in a row, then
 * moves to the next one. The FIFO keeps the order, so the order in which
 * the RX channels finish their packets is the order chosen by the
 * scheduler: the RX handler logs it (channel, packet, time).
 */

#include "xparameters.h"
#include "xmcdma.h"
#include "xmcdma_hw.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xstatus.h"
#include "xscugic.h"
#include "xil_exception.h"
#include "xtime_l.h"

/* ---------------------------------------------------------------------- */
/* Memory map (DDR: 0x0010_0000 .. 0x1FFF_FFFF, program at the start)      */
/* ---------------------------------------------------------------------- */
#define TX_BD_SPACE_BASE   0x10000000U   /* TX descriptors (MM2S)       */
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define TX_BUFFER_BASE     0x11000000U   /* data to send                */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_CHANS          4             /* MCDMA channels are 1..4     */
#define BDS_PER_CHAN       16            /* descriptors per channel     */
#define MAX_PKTS           BDS_PER_CHAN  /* packets per channel, max    */
#define PKT_BYTES          (16 * 1024)   /* 16 KB: ~40 us on the stream */
#define PKT_WORDS          (PKT_BYTES / 4)

/* Each channel has its own descriptor chain and its own buffers */
#define BD_CHAN_STRIDE     0x1000U       /* 16 BDs x 64 B = 1 KB used   */
#define BUF_CHAN_STRIDE    0x100000U     /* up to 16 x 16 KB = 256 KB   */
#define TX_BD_BASE(ch)     (TX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define TX_BUF_BASE(ch)    (TX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT       10000000U

static XMcdma Mcdma;

static int setup_rx(XMcdma *dma, int ch);
static int prepare_tx(XMcdma *dma, int ch);
static int check_data(int ch);
static void print_regs(XMcdma *dma);

/* ---------------------------------------------------------------------- */
/* Stage 3: one interrupt line per channel and direction                  */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID

/* GIC IDs from xparameters.h: index = channel (entry 0 unused) */
static const u16 TxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_MM2S_CH1_INTROUT_VEC_ID,     /* 61 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH2_INTROUT_VEC_ID,     /* 62 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH3_INTROUT_VEC_ID,     /* 63 */
    XPAR_FABRIC_MCDMA_0_MM2S_CH4_INTROUT_VEC_ID };   /* 64 */
static const u16 RxIrqId[NUM_CHANS + 1] = { 0,
    XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID,     /* 65 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH2_INTROUT_VEC_ID,     /* 66 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH3_INTROUT_VEC_ID,     /* 67 */
    XPAR_FABRIC_MCDMA_0_S2MM_CH4_INTROUT_VEC_ID };   /* 68 */

/* Interrupt coalescing per channel, 1..255 packets.
   Stage 4: 1, so the RX handler runs once per packet and can log the
   order in which the packets crossed the stream. */
#define COALESCE_COUNT     1
/* Delay timer (1..255, the driver does not accept 0). Its interrupt
   stays disabled; see the experiment in the guide. */
#define COALESCE_DELAY     255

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

/* ---------------------------------------------------------------------- */
/* Stage 4: scheduler experiment. EDIT THESE TWO TABLES.                  */
/* ---------------------------------------------------------------------- */
/* MM2S WRR weight per channel (1..15): how many packets a channel may
   send in a row before the scheduler moves to the next channel */
static const u8 Weight[NUM_CHANS + 1]   = { 0,  1, 1, 1, 1 };
/* Packets per channel (1..MAX_PKTS): the load of each channel */
static const int NumPkts[NUM_CHANS + 1] = { 0,  8, 8, 8, 8 };

/* Arrival log, filled by the RX handler: one entry per packet */
#define LOG_SIZE           (NUM_CHANS * MAX_PKTS)
static volatile u8  log_ch[LOG_SIZE];
static volatile u16 log_pkt[LOG_SIZE];     /* TUSER = packet number      */
static volatile u32 log_ticks[LOG_SIZE];   /* global timer, since start  */
static volatile int log_n = 0;
static XTime t_start;

static void print_trace(void);

int main(void)
{
    XMcdma_Config *cfg;
    UINTPTR base;
    u32 timeout = POLL_TIMEOUT;
    int status;
    int ch;
    int total = 0;
    int failed = 0;

    xil_printf("\r\n=== AXI MCDMA: WRR scheduler, %d channels ===\r\n", NUM_CHANS);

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
    if (cfg->TxNumChannels < NUM_CHANS || cfg->RxNumChannels < NUM_CHANS) {
        xil_printf("ERROR: the hardware has fewer than %d channels\r\n", NUM_CHANS);
        return XST_FAILURE;
    }
    base = cfg->BaseAddress;

    /* Check the experiment tables */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (Weight[ch] < 1 || Weight[ch] > 15 ||
            NumPkts[ch] < 1 || NumPkts[ch] > MAX_PKTS) {
            xil_printf("ERROR: ch%d: weight must be 1..15 and packets 1..%d\r\n",
                       ch, MAX_PKTS);
            return XST_FAILURE;
        }
        total += NumPkts[ch];
    }

    /* 2. Interrupt controller BEFORE starting any channel */
    status = setup_intr(&Mcdma);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: setup_intr failed\r\n");
        return XST_FAILURE;
    }

    /* 3. WRR weights: MM2S register 0x18, 4 bits per channel (ch1 = [3:0]) */
    xil_printf("TX_WRR after reset: 0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_TX_WRR_REG_OFFSET));
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (XMCdma_SetChan_Weight(XMcdma_GetMcdmaTxChan(&Mcdma, ch), Weight[ch])
            != XST_SUCCESS) {
            return XST_FAILURE;
        }
        xil_printf("ch%d: weight %d, %d packets of %d bytes\r\n",
                   ch, Weight[ch], NumPkts[ch], PKT_BYTES);
    }
    xil_printf("TX_WRR programmed:  0x%08x\r\n",
               XMcdma_ReadReg(base, XMCDMA_TX_WRR_REG_OFFSET));

    /* 4. RX first (all channels) */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: setup_rx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 5. Prepare the 4 TX chains WITHOUT starting them: filling 16 KB
          buffers takes much longer than sending a packet, and we want the
          4 channels to compete from the same moment */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (prepare_tx(&Mcdma, ch) != XST_SUCCESS) {
            xil_printf("ERROR: prepare_tx ch%d failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 6. Start the 4 TX channels back to back (a few us apart) */
    XTime_GetTime(&t_start);
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (XMcDma_ChanToHw(XMcdma_GetMcdmaTxChan(&Mcdma, ch)) != XST_SUCCESS) {
            xil_printf("ERROR: TX ch%d ChanToHw failed\r\n", ch);
            return XST_FAILURE;
        }
    }

    /* 7. Wait for the handlers */
    while (!all_done() && !dma_error) {
        if (--timeout == 0) {
            xil_printf("TIMEOUT:\r\n");
            for (ch = 1; ch <= NUM_CHANS; ch++) {
                xil_printf("  ch%d: TX %d/%d (%d IRQs), RX %d/%d (%d IRQs)\r\n",
                           ch, tx_done[ch], NumPkts[ch], tx_irqs[ch],
                           rx_done[ch], NumPkts[ch], rx_irqs[ch]);
            }
            return XST_FAILURE;
        }
    }
    if (dma_error) {
        xil_printf("ERROR: a channel reported an error\r\n");
        return XST_FAILURE;
    }

    /* 8. What each channel did, and in which order the packets arrived */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d: TX %d BDs in %d IRQs | RX %d BDs in %d IRQs | "
                   "wrong TID/TDEST %d\r\n",
                   ch, tx_done[ch], tx_irqs[ch], rx_done[ch], rx_irqs[ch],
                   rx_bad_sb[ch]);
        if (rx_bad_sb[ch]) {
            failed++;
        }
    }
    print_trace();
    print_regs(&Mcdma);

    /* 9. Compare received data with sent data, channel by channel */
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            failed++;
        }
    }
    if (failed) {
        xil_printf("FAIL: %d problem(s) found\r\n", failed);
        return XST_FAILURE;
    }

    xil_printf("PASS: %d packets on %d channels\r\n", total, NUM_CHANS);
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
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* This channel's own chain of BDS_PER_CHAN descriptors */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Clear RX buffers and push them to DDR, so no dirty cache line
       is written back on top of the data the DMA will write later */
    for (i = 0; i < NumPkts[ch] * PKT_WORDS; i++) {
        rx[i] = 0;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    /* One descriptor per buffer */
    for (i = 0; i < NumPkts[ch]; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Start the channel: CURDESC, CCR.RS (only the first time), CR.Fetch,
       TAILDESC and its bit in CHEN */
    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* TX (MM2S) channel ch: build the chain, but do NOT start it             */
/* ---------------------------------------------------------------------- */
static int prepare_tx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaTxChan(dma, ch);
    XMcdma_Bd *bd;
    UINTPTR buf = TX_BUF_BASE(ch);
    u32 *tx = (u32 *)TX_BUF_BASE(ch);
    int status;
    int p, w;

    /* Stage 3: handlers, coalescing and IOC/error interrupts */
    if (chan_irq_enable(chan) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    status = XMcDma_ChanBdCreate(chan, TX_BD_BASE(ch), BDS_PER_CHAN);
    if (status != XST_SUCCESS) {
        xil_printf("TX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Test pattern: channel c, packet p, word w -> 0xCCPPWWWW
       (only the low 16 bits of w fit: 16 KB = 4096 words) */
    for (p = 0; p < NumPkts[ch]; p++) {
        for (w = 0; w < PKT_WORDS; w++) {
            tx[p * PKT_WORDS + w] = ((u32)ch << 24) | ((u32)p << 16) | (u32)w;
        }
    }
    Xil_DCacheFlushRange(TX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    for (p = 0; p < NumPkts[ch]; p++) {
        bd = XMcdma_GetChanCurBd(chan);

        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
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

    /* No XMcDma_ChanToHw here: main() starts the 4 channels together */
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
    if (cfg == NULL) {
        return XST_FAILURE;
    }
    status = XScuGic_CfgInitialize(&Intc, cfg, cfg->CpuBaseAddress);
    if (status != XST_SUCCESS) {
        return XST_FAILURE;
    }

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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
        if (status != XST_SUCCESS) {
            return XST_FAILURE;
        }
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler, rx);
        if (status != XST_SUCCESS) {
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
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE_COUNT, COALESCE_DELAY)
        != XST_SUCCESS) {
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
    XTime now;
    int n;
    int i;

    XTime_GetTime(&now);
    n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);

    bd = bd_first;
    for (i = 0; i < n; i++) {
        u32 sts;

        if (chan->IsRxChan) {
            u32 sb = XMcDma_GetBdSbandStats(bd);
            u32 tid = (sb & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
            u32 tdest = (sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
            u32 tuser = sb & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

            sts = XMcDma_BdGetSts(bd);
            if (tid != (u32)id || tdest != (u32)(id - 1)) {
                rx_bad_sb[id]++;
            }

            /* Stage 4: log the arrival (channel, packet, time) */
            if (log_n < LOG_SIZE) {
                log_ch[log_n] = (u8)id;
                log_pkt[log_n] = (u16)tuser;
                log_ticks[log_n] = (u32)(now - t_start);
                log_n++;
            }
        } else {
            sts = XMcDma_TxBdGetSts(bd);
        }
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK)) {
            dma_error = 1;
        }
        bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
    }

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);
    }

    /* No xil_printf here: the UART is slow, keep the handler short */
    if (chan->IsRxChan) {
        rx_done[id] += (n > 0) ? n : 0;
        rx_irqs[id]++;
    } else {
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
        if (tx_done[ch] < NumPkts[ch] || rx_done[ch] < NumPkts[ch]) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Stage 4: order and time in which the packets arrived at S2MM           */
/* ---------------------------------------------------------------------- */
static u32 ticks_to_us(u32 ticks)
{
    return (u32)(((u64)ticks * 1000000U) / COUNTS_PER_SECOND);
}

static void print_trace(void)
{
    u32 last_us[NUM_CHANS + 1] = { 0 };
    int i;
    int ch;

    xil_printf("Arrival order at S2MM (channel of each packet):\r\n ");
    for (i = 0; i < log_n; i++) {
        xil_printf(" %d", log_ch[i]);
    }
    xil_printf("\r\n");

    for (i = 0; i < log_n; i++) {
        u32 us = ticks_to_us(log_ticks[i]);

        xil_printf("  #%d: ch%d pkt %d at %d us\r\n",
                   i + 1, log_ch[i], log_pkt[i], us);
        last_us[log_ch[i]] = us;
    }
    for (ch = 1; ch <= NUM_CHANS; ch++) {
        xil_printf("ch%d finished at %d us\r\n", ch, last_us[ch]);
    }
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

    for (ch = 1; ch <= NUM_CHANS; ch++) {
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
    Xil_DCacheInvalidateRange(RX_BUF_BASE(ch), NumPkts[ch] * PKT_BYTES);

    for (i = 0; i < NumPkts[ch] * PKT_WORDS; i++) {
        if (rx[i] != tx[i]) {
            if (errors < 10) {
                xil_printf("  ch%d word %d: expected 0x%08x, got 0x%08x\r\n",
                           ch, i, tx[i], rx[i]);
            }
            errors++;
        }
    }
    xil_printf("check_data ch%d: %d errors\r\n", ch, errors);
    return (errors == 0) ? XST_SUCCESS : XST_FAILURE;
}
```

</details>
