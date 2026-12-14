# 6. Iteración 2 en Vitis: las rampas del PL llegan a la DDR

Hardware: [guía 5](05_rampas_pl.md) (`mcdma_ramp`, XSA `Products/mcdma_ramp_bd_wrapper.xsa`).
La aplicación nueva es **`ramp_app`**, en el mismo workspace `Vitis/` que `mcdma_app`, que no se
toca. El código va por etapas, como en la [guía 3](03_vitis_baremetal.md): la etapa 1 es un
programa completo que creas en `Vitis/ramp_app/src/main.c`; las siguientes son cambios numerados.

| Etapa | Qué aprende | Estado |
|---|---|---|
| 1 | Una rampa (canal 1) por polling: control por GPIO, continuidad de la rampa, sideband, tiempo | ✅ verificada en la placa |
| 2 | Las 4 rampas a la vez: el switch reparte por `TDEST`, cada una en su canal | — |
| 3 | Streaming continuo: anillo de descriptores re-armado en la interrupción; caudal máximo sin overflow | — |

Diferencia de fondo con la iteración 1: allí el PS decidía **cuándo** salían los datos (al
arrancar el MM2S). Aquí los datos nacen solos en el PL a su ritmo, y el PS solo puede tener
**descriptores listos a tiempo**. Si un paquete llega a un canal **sin descriptores**, el S2MM
**lo descarta entero y lo cuenta** (*packet drop*, visto en la etapa 1): no frena el stream, para
no bloquear a los demás canales. La rampa solo pierde muestras (`overflow`) si el DMA en conjunto
no da abasto, es decir, si el stream se frena por falta de ancho de banda hacia la DDR.

## 6.0 Plataforma y aplicación

`platform.tcl`, `app.tcl` y `run.tcl` aceptan ahora un argumento: sin nada siguen siendo los de la
iteración 1 (`mcdma`); con **`ramp`** usan el XSA de las rampas. En **Git Bash**:

```bash
cd /c/GitHub/PYNQ_MultichannelDma_prj/Vitis   # o /d/GitHub/... según el PC
./xsct.sh platform.tcl ramp   # crea mcdma_ramp_platform/ desde Products/mcdma_ramp_bd_wrapper.xsa
./xsct.sh app.tcl ramp        # crea ramp_app (Empty Application en C)
```

`xsct.sh` busca Vitis 2022.2 en `C:\Xilinx` o `D:\Xilinx` y lanza `xsct.bat` con un PATH corto
solo para ese proceso. Usa siempre el wrapper: con un PATH de Windows largo, `app build` se
cuelga para siempre (ver [Vitis/README.md](../Vitis/README.md#por-qué-xsctsh)).

Ya probé estos tres pasos en una copia aislada del workspace (y la compilación del código de la
etapa 1). `app.tcl` crea `ramp_app/src/` con `lscript.ld` y sin `main.c`: ese archivo lo creas tú.

Datos de tu hardware (`xparameters.h` del BSP generado con tu XSA `mcdma_ramp-v0.0.0-23357BA-dirty`):

| Qué | Macro | Valor |
|---|---|---|
| MCDMA: base / device ID | `XPAR_MCDMA_0_BASEADDR` / `XPAR_MCDMA_0_DEVICE_ID` | `0x43C0_0000` / 0 |
| MM2S incluido | `XPAR_MCDMA_0_INCLUDE_MM2S` | **0** (el driver lo respeta: `HasMM2S = 0`) |
| Canales S2MM | `XPAR_MCDMA_0_NUM_S2MM_CHANNELS` | 4 |
| IRQ S2MM canal 1..4 | `XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID` … | **61..64** |
| AXI GPIO: base / device ID | `XPAR_GPIO_0_BASEADDR` / `XPAR_GPIO_0_DEVICE_ID` | `0x4120_0000` / 0 |
| GPIO de dos canales | `XPAR_GPIO_0_IS_DUAL` | 1 |

Ejecutar (placa en JTAG, terminal serie a 115200 abierto), en **Git Bash** desde `Vitis/`:

```bash
./xsct.sh -eval "setws .; app build -name ramp_app"
./xsct.sh run.tcl ramp
```

## 6.1 Etapa 1: una rampa, por polling

### Qué hace

1. Inicializa el MCDMA (el driver lo resetea; sin MM2S solo toca el S2MM) y el AXI GPIO, con las
   rampas paradas.
2. Arma **8 descriptores RX** de 2048 bytes en el canal 1: un paquete de la rampa son 512
   palabras de 32 bits (`PKT_WORDS` del VHDL).
3. **Después** arranca la rampa 1 con periodo 100 (una muestra cada 1 µs = 1 Msps): escribe
   `0x00640001` en el GPIO (periodo 100 = `0x64` en `[31:16]`, enable en el bit 0).
4. Espera por polling a que los 8 descriptores se completen, sin imprimir nada mientras tanto
   (una línea de UART a 115200 tarda ~7 ms, más que toda la transferencia), y apunta el tiempo.
5. Lee el contador `overflow` de la rampa y la para.
6. Imprime cada descriptor (bytes, estado, `TID`, `TDEST`, `TUSER`) y revisa los datos: las
   4096 palabras deben ser `0x1000_0000`, `0x1000_0001`, … `0x1000_0FFF`, sin un solo salto.

El orden de 2 y 3 importa: los datos de un ADC no esperan. Si la rampa arranca antes de que haya
descriptores, las primeras muestras se acumulan en la FIFO y, si tarda, se pierden.

### El código

Crea **`Vitis/ramp_app/src/main.c`** con esto:

```c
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
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define RAMP_CH            1             /* ramp / S2MM channel (1..4)  */
#define BDS_PER_CHAN       16            /* descriptors in the chain    */
#define NUM_PKTS           8             /* packets to receive          */
#define PKT_WORDS          512           /* = generic PKT_WORDS in HW   */
#define PKT_BYTES          (PKT_WORDS * 4)
#define TOTAL_BYTES        (NUM_PKTS * PKT_BYTES)

#define BD_CHAN_STRIDE     0x1000U
#define BUF_CHAN_STRIDE    0x100000U
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define POLL_TIMEOUT       10000000U

/* ---------------------------------------------------------------------- */
/* Ramp control through the AXI GPIO (see docs/05_rampas_pl.md)            */
/*   GPIO channel 1 (out): [3:0] enable per ramp, [31:16] period (cycles)  */
/*   GPIO channel 2 (in):  overflow counter of ramp n in [8n-1 : 8n-8]     */
/* ---------------------------------------------------------------------- */
#define RAMP_PERIOD        100           /* 100 x 10 ns = 1 Msample/s   */
#define GPIO_CTRL          1
#define GPIO_STATUS        2
#define CTRL_WORD(en, per) ((((u32)(per) & 0xFFFFU) << 16) | ((u32)(en) & 0xFU))

static XMcdma Mcdma;
static XGpio  Gpio;
static XTime  t_last;                    /* when the last packet arrived */

static int setup_rx(XMcdma *dma, int ch);
static int wait_rx(XMcdma_ChanCtrl *chan, int expected);
static int check_data(int ch);
static u32 ramp_overflow(int ch);
static void print_regs(XMcdma *dma);

int main(void)
{
    XMcdma_Config *cfg;
    XTime t0, t1;
    u32 us, expected_us;
    int status;

    xil_printf("\r\n=== Iteration 2, stage 1: PL ramp -> S2MM ch%d (polling) ===\r\n",
               RAMP_CH);

    /* 1. MCDMA driver (it also resets the MCDMA) */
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
    xil_printf("MCDMA at 0x%08x: MM2S %s, S2MM %s with %d channels\r\n",
               (u32)cfg->BaseAddress,
               cfg->HasMM2S ? "yes" : "no", cfg->HasS2MM ? "yes" : "no",
               cfg->RxNumChannels);
    if (!cfg->HasS2MM || cfg->RxNumChannels < RAMP_CH) {
        xil_printf("ERROR: this is not the mcdma_ramp hardware\r\n");
        return XST_FAILURE;
    }

    /* 2. AXI GPIO: ramps stopped (it is also the reset value) */
    status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: XGpio_Initialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    xil_printf("GPIO at 0x%08x: ctrl 0x%08x, overflow counters 0x%08x\r\n",
               (u32)XPAR_GPIO_0_BASEADDR,
               XGpio_DiscreteRead(&Gpio, GPIO_CTRL),
               XGpio_DiscreteRead(&Gpio, GPIO_STATUS));

    /* 3. RX BEFORE the ramp: the data cannot wait in memory for us */
    if (setup_rx(&Mcdma, RAMP_CH) != XST_SUCCESS) {
        return XST_FAILURE;
    }

    /* 4. Start the ramp: from this moment the samples come by themselves */
    XTime_GetTime(&t0);
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(1U << (RAMP_CH - 1), RAMP_PERIOD));

    /* 5. Wait for the NUM_PKTS packets (t1 is taken inside, before printing) */
    status = wait_rx(XMcdma_GetMcdmaRxChan(&Mcdma, RAMP_CH), NUM_PKTS);
    t1 = t_last;

    /* 6. Overflow now, then stop the ramp (it finishes the packet in
          progress; with no descriptors left it stays in the FIFO) */
    xil_printf("ramp %d overflow counter: %d\r\n", RAMP_CH, (int)ramp_overflow(RAMP_CH));
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    if (status != XST_SUCCESS) {
        print_regs(&Mcdma);
        return XST_FAILURE;
    }

    us = (u32)((t1 - t0) / (COUNTS_PER_SECOND / 1000000U));
    expected_us = (u32)((u64)NUM_PKTS * PKT_WORDS * RAMP_PERIOD / 100U);
    xil_printf("%d packets in %d us (ramp alone: %d us at %d ns per sample)\r\n",
               NUM_PKTS, us, expected_us, RAMP_PERIOD * 10);

    print_regs(&Mcdma);

    if (check_data(RAMP_CH) != XST_SUCCESS) {
        xil_printf("FAIL\r\n");
        return XST_FAILURE;
    }
    xil_printf("PASS: %d packets of %d bytes from ramp %d, no sample lost\r\n",
               NUM_PKTS, PKT_BYTES, RAMP_CH);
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    /* Fill with a marker the ramp never produces, and push it to DDR */
    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        rx[i] = 0xDEADBEEFU;
    }
    Xil_DCacheFlushRange(RX_BUF_BASE(ch), TOTAL_BYTES);

    for (i = 0; i < NUM_PKTS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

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
/* Poll the RX channel until 'expected' descriptors are completed.         */
/* While the ramp runs, only store status and sideband: one UART line      */
/* takes ~7 ms at 115200 baud, longer than the whole transfer. Print and   */
/* check them after the last packet.                                       */
/* ---------------------------------------------------------------------- */
static u32 RxSts[NUM_PKTS];
static u32 RxSb[NUM_PKTS];
static u32 RxLen[NUM_PKTS];

static int wait_rx(XMcdma_ChanCtrl *chan, int expected)
{
    XMcdma_Bd *bd_first;
    XMcdma_Bd *bd;
    u32 timeout = POLL_TIMEOUT;
    int id = chan->Chan_id;
    int bad = 0;
    int done = 0;
    int n;
    int i;

    while (done < expected) {
        n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);
        if (n <= 0) {
            if (--timeout == 0) {
                xil_printf("RX ch%d: TIMEOUT, only %d/%d completed\r\n",
                           id, done, expected);
                return XST_FAILURE;
            }
            continue;
        }

        bd = bd_first;
        for (i = 0; i < n && done + i < expected; i++) {
            RxSts[done + i] = XMcDma_BdGetSts(bd);
            RxSb[done + i]  = XMcDma_GetBdSbandStats(bd);
            RxLen[done + i] = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
            bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
        }

        if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
            xil_printf("RX ch%d: BdChainFree failed\r\n", id);
            return XST_FAILURE;
        }
        done += n;
    }
    XTime_GetTime(&t_last);

    /* Now there is time to print: one line per packet */
    for (i = 0; i < expected; i++) {
        u32 sts = RxSts[i];
        u32 tid = (RxSb[i] & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
        u32 tdest = (RxSb[i] & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
        u32 tuser = RxSb[i] & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

        xil_printf("RX ch%d BD %d: %d bytes, status 0x%08x, TID %d TDEST %d TUSER %d\r\n",
                   id, i, RxLen[i], sts & XMCDMA_BD_STS_ALL_MASK, tid, tdest, tuser);

        /* One whole packet per descriptor, from ramp 'id', numbered i */
        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK) ||
            RxLen[i] != PKT_BYTES ||
            tid != (u32)id || tdest != (u32)(id - 1) || tuser != (u32)i) {
            bad++;
        }
    }

    xil_printf("RX ch%d: %d/%d descriptors completed, %d wrong\r\n",
               id, expected, expected, bad);
    return bad ? XST_FAILURE : XST_SUCCESS;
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

    xil_printf("first words: 0x%08x 0x%08x 0x%08x ... last 0x%08x\r\n",
               rx[0], rx[1], rx[2], rx[NUM_PKTS * PKT_WORDS - 1]);

    for (i = 0; i < NUM_PKTS * PKT_WORDS; i++) {
        u32 w = rx[i];
        u32 sample = w & 0x0FFFFFFFU;

        if ((w >> 28) != (u32)ch) {
            /* Not a sample of this ramp (e.g. 0xDEADBEEF: never written) */
            if (errors < 10) {
                xil_printf("  word %d: 0x%08x is not from ramp %d\r\n", i, w, ch);
            }
            errors++;
            continue;
        }
        if (sample != expected) {
            /* Samples lost before this word: the ramp jumped */
            if (gaps < 10) {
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

/* ---------------------------------------------------------------------- */
/* S2MM common registers and channel registers                            */
/* ---------------------------------------------------------------------- */
static void print_regs(XMcdma *dma)
{
    UINTPTR rx = dma->Config.BaseAddress + XMCDMA_RX_OFFSET;
    int ch;

    xil_printf("S2MM: CCR 0x%08x CSR 0x%08x CHEN 0x%08x ERR 0x%08x\r\n",
               XMcdma_ReadReg(rx, XMCDMA_CCR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CSR_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_CHEN_OFFSET),
               XMcdma_ReadReg(rx, XMCDMA_ERR_OFFSET));
    for (ch = 1; ch <= 4; ch++) {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: S2MM CR 0x%08x SR 0x%08x\r\n", ch,
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off));
    }
}
```

Lo nuevo respecto a la iteración 1, en pocas palabras:

- **`xgpio.h`**: `XGpio_Initialize`, `XGpio_DiscreteWrite(&Gpio, 1, ctrl)` y
  `XGpio_DiscreteRead(&Gpio, 2)`. El sentido de cada canal ya lo fija el hardware (todo salida /
  todo entrada), así que no hace falta `XGpio_SetDataDirection`.
- **`CTRL_WORD(en, per)`** arma el registro de control de la guía 5.
- **Comprobación de datos** por continuidad: no se compara contra un buffer TX (no lo hay), sino
  que cada palabra debe ser la anterior + 1. Una palabra que no lleva el canal en `[31:28]` (por
  ejemplo `0xDEADBEEF`, la marca con la que se llenó el buffer) es una palabra que el DMA nunca
  escribió.
- **`TUSER` = número de paquete** de la rampa: el descriptor *i* debe traer el paquete *i*.

### Salida en la placa

Esta es la salida real (mi primera versión de la salida esperada tenía dos errores, corregidos
abajo: el `status` impreso y el orden de la línea del `overflow`).

```
=== Iteration 2, stage 1: PL ramp -> S2MM ch1 (polling) ===
MCDMA at 0x43C00000: MM2S no, S2MM yes with 4 channels
GPIO at 0x41200000: ctrl 0x00640000, overflow counters 0x00000000
RX ch1: BDs at 0x10010000, buffers at 0x12000000, 8 armed
RX ch1 BD 0: 2048 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 0
RX ch1 BD 1: 2048 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 1
...
RX ch1 BD 7: 2048 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 7
RX ch1: 8/8 descriptors completed, 0 wrong
ramp 1 overflow counter: 0
8 packets in 4107 us (ramp alone: 4096 us at 1000 ns per sample)
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x00000001 ERR 0x00000000
ch1: S2MM CR 0x00010101 SR 0x00010131
ch2: S2MM CR 0x00010100 SR 0x00010101
ch3: S2MM CR 0x00010100 SR 0x00010101
ch4: S2MM CR 0x00010100 SR 0x00010101
first words: 0x10000000 0x10000001 0x10000002 ... last 0x10000FFF
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 8 packets of 2048 bytes from ramp 1, no sample lost
```

Cómo leerla:

- **`status 0x8C000000`**: Cmplt (bit 31) + RXSOF (27) + RXEOF (26). El código imprime
  `sts & XMCDMA_BD_STS_ALL_MASK`, y esa máscara es `0xFC000000`: deja fuera los bytes (por eso
  los bytes van aparte, con `GetActualLength`). Es lo mismo que salía en la iteración 1. Cada
  paquete de la rampa cayó entero en un descriptor (SOF y EOF en el mismo).
- **El orden de las líneas**: `wait_rx` imprime los descriptores antes de volver, y el `overflow`
  se lee después.
- **4107 µs, y la rampa sola son 4096 µs**: el tiempo lo pone la rampa, no el DMA. Los 11 µs
  de más son la latencia del último paquete: la FIFO en modo paquete lo retiene hasta ver su
  `TLAST` (512 ciclos = 5 µs para reenviarlo) y el S2MM lo escribe en la DDR.
- **`overflow 0`** y **0 gaps**: a 4 MB/s sobra todo.
- **`CSR 0x00000002`**: Idle (bit 1). **`CHEN 0x1`**: solo el canal 1, como tras el reset.
- **`ch1 SR 0x00010131`**: frente al `0x00010121` de la iteración 1 aparece el bit 4 (`0x10`),
  que es **`XMCDMA_IRQ_PKTDROP_MASK`**: el S2MM **descartó paquetes**. Cuando se acabaron los 8
  descriptores la rampa siguió mandando paquetes (la paramos ~60 ms después, tras imprimir), y
  el canal 1 ya no tenía dónde ponerlos. En el HDL del IP (`axi_mcdma_s2mm_tdest`), al empezar
  cada paquete el S2MM mira su canal (por `TDEST`): si no está habilitado, está sin descriptores
  (*idle*) o el DMA está parado, el paquete **se descarta** y suma 1 a un contador. Así un canal
  sin descriptores no bloquea a los demás. El experimento B lo cuenta.
- Los canales 2..4 siguen en sus valores de reset (`CR 0x00010100`, `SR 0x00010101`, los mismos
  que vimos desde PYNQ).

### Experimento A: la rampa a toda velocidad

Cambia el periodo a 1 (una muestra por ciclo de 100 MHz = **400 MB/s**, el máximo del stream de
32 bits):

```c
#define RAMP_PERIOD        1             /* 1 x 10 ns = 100 Msample/s   */
```

Ahora el tiempo de la rampa sola son 41 µs para los 16 KB. La pregunta es si el S2MM escribe en
la DDR a 400 MB/s sostenidos. En la iteración 1 medimos ~306 MB/s, pero con HP0 leyendo (MM2S) y
escribiendo (S2MM) a la vez; ahora solo escribe. Mira tres cosas:

- el tiempo total frente a 41 µs;
- `overflow` y los *gaps* de `check_data` (deberían coincidir, como en la simulación);
- si hay gaps, en qué palabras aparecen: al principio el DMA tiene los descriptores ya leídos, y
  la FIFO aguanta 4 paquetes.

**Resultado en la placa (periodo 1):**

```
ramp 1 overflow counter: 255
8 packets in 98 us (ramp alone: 40 us at 10 ns per sample)
first words: 0x10000000 0x10000001 0x10000002 ... last 0x100010BB
  word 3953: sample 3970, expected 3953 (17 lost)
  word 3969: sample 4005, expected 3986 (19 lost)
  word 3981: sample 4018, expected 4017 (1 lost)
  word 3985: sample 4040, expected 4022 (18 lost)
  word 4001: sample 4094, expected 4056 (38 lost)
  word 4017: sample 4129, expected 4110 (19 lost)
  ...
check_data ch1: 4096 words, 0 foreign, 10 gaps, 188 samples lost
```

Los descriptores siguen perfectos (8 × 2048 bytes, `TUSER` 0..7): la rampa nunca rompe un
paquete, solo salta muestras dentro de él, igual que un ADC. Las cuentas cuadran:
`0x10BB` = 4283 = 4095 + 188, y `overflow` saturó en 255 (≥ 188; siguió contando después).

Lo que dicen los números:

- **El S2MM escribió a ~170–190 MB/s**, no a 400. Tres medidas independientes coinciden:
  - tiempo: 16 KB en 98 µs ≈ **167 MB/s**;
  - primera pérdida en la palabra 3953: la FIFO (2048) se llena cuando la rampa le saca
    2048 palabras de ventaja; 2048 / (1 − r) = 3953 → el DMA drena r ≈ 0,48 palabras por ciclo
    ≈ **193 MB/s**;
  - el patrón: **16 palabras pasan, ~19 se pierden**, una y otra vez → 16 / 35 ≈ 0,46 ≈
    **183 MB/s**.
- **16 palabras = una ráfaga AXI** (*Max Burst Size* 16 × 4 bytes = 64 B). El S2MM acepta una
  ráfaga y tarda ~35 ciclos (350 ns) en poder aceptar la siguiente: escribe en la DDR de a una
  ráfaga por vez.
- **En la iteración 1 el S2MM escribía a ~306 MB/s**, y eso con el MM2S leyendo a la vez por el
  mismo HP0. La diferencia de hardware está en el camino a HP0: allí iba por un interconnect
  propio (`axi_mem_intercon`, 3 esclavos → 1 maestro); aquí, la automatización lo metió en el
  mismo crossbar 3×3 que los registros (`ps7_0_axi_periph`, paso 11 de la guía 5). Es la
  sospecha principal, pero **no está demostrada**: para saberlo hay que separar el camino y
  repetir este experimento.

### Experimento B: ¿dónde fueron los paquetes 9, 10, 11…?

El S2MM tiene dos contadores de paquetes descartados (`xmcdma_hw.h`):

| Registro | Offset (desde la base S2MM, `+0x500`) | Qué cuenta |
|---|---|---|
| `XMCDMA_CPKTDROP_OFFSET` | `0x14` | todos los canales |
| `XMCDMA_PKTDROP_OFFSET` | `0x58 + (n − 1) · 0x40` | el canal *n* (junto a su CR `0x40` y SR `0x44`) |

Con `RAMP_PERIOD` 100, en `main`, paso 6, **reemplaza** la línea

```c
    xil_printf("ramp %d overflow counter: %d\r\n", RAMP_CH, (int)ramp_overflow(RAMP_CH));
```

por este bloque (lee los contadores **antes** de parar la rampa):

```c
    {
        UINTPTR rxb = Mcdma.Config.BaseAddress + XMCDMA_RX_OFFSET;
        XTime now;

        XTime_GetTime(&now);
        xil_printf("after %d us: ramp %d overflow %d, packets dropped by S2MM: ch%d %d, total %d\r\n",
                   (int)((now - t0) / (COUNTS_PER_SECOND / 1000000U)),
                   RAMP_CH, (int)ramp_overflow(RAMP_CH), RAMP_CH,
                   (int)XMcdma_ReadReg(rxb, XMCDMA_PKTDROP_OFFSET +
                                            (RAMP_CH - 1) * XMCDMA_NXTCHAN_OFFSET),
                   (int)XMcdma_ReadReg(rxb, XMCDMA_CPKTDROP_OFFSET));
    }
```

Predicción: entre el arranque y esta línea pasan ~60 ms, casi todo imprimiendo las líneas de los
descriptores por la UART. A un paquete cada 512 µs son ~115 paquetes, y solo 8 tenían
descriptor: **~107 descartados**, y aun así **`overflow 0`**: la rampa nunca notó nada, porque el
S2MM siguió aceptando el stream (y tirándolo).

#### Salida en la placa

```
RX ch1: 8/8 descriptors completed, 0 wrong
after 50344 us: ramp 1 overflow 0, packets dropped by S2MM: ch1 90, total 90
8 packets in 4107 us (ramp alone: 4096 us at 1000 ns per sample)
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x00000001 ERR 0x00000000
ch1: S2MM CR 0x00010101 SR 0x00010131
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 8 packets of 2048 bytes from ramp 1, no sample lost
```

- **La cuenta cierra exacta.** En 50 344 µs la rampa terminó ⌊50 344 / 512⌋ = **98 paquetes**
  (el 99 iba por la mitad y aún no cuenta): 8 con descriptor + **90 descartados**. La predicción
  decía ~60 ms y ~107; el tiempo hasta la línea fue menor, pero la relación es la esperada.
- **Total = ch1**: el contador común (`0x14`) es la suma de los de canal y solo el 1 recibió stream.
- **`overflow 0`** con 90 paquetes tirados: la rampa no se entera. El S2MM descarta el paquete
  entero a la velocidad del stream (no frena `TREADY`), por eso los 8 primeros siguen intactos
  (0 gaps) y el SR conserva el bit 4 (PKTDROP) igual que en la etapa 1.
- **Por qué 50 ms y no 60**: cada línea de la UART tardó ~5,7 ms, no 7. Otra corrida en la
  PYNQ-Z1 con el mismo bitstream dio `after 50343 us … ch1 90, total 90`: el mismo resultado.

Esto cambia la etapa 3: si el PS no re-arma descriptores a tiempo, lo que se pierde son
**paquetes enteros** (contador de *packet drop*), no muestras sueltas. El `overflow` de la rampa
solo mide si el ancho de banda hacia la DDR alcanza. Y como `TUSER` lleva el número de paquete,
un salto en `TUSER` entre dos descriptores dice **cuántos** paquetes se perdieron y **cuáles**.

### Experimento A': repetir A con HP0 separado

Requiere el hardware de la [sección 5.7](05_rampas_pl.md#57-separar-el-camino-a-hp0-por-qué-el-s2mm-va-a-180-mbs)
(S2MM y SG con su propio interconnect hacia HP0). El código es **el mismo** del experimento A:
solo cambia el bitstream.

1. Regenera la plataforma con el XSA nuevo (en **Git Bash**, desde `Vitis/`):

   ```bash
   rm -rf mcdma_ramp_platform
   ./xsct.sh platform.tcl ramp
   ./xsct.sh app.tcl ramp
   ```

   Borrar la carpeta es importante: `run.tcl` programa el primer `.bit` que encuentra en
   `mcdma_ramp_platform/hw`, y el nombre del `.bit` lleva la versión.

2. En `main.c`, el periodo a 1, igual que en el experimento A (el bloque del experimento B puede
   quedarse; con periodo 1 contará muchos más paquetes descartados, y no importa):

   ```c
   #define RAMP_PERIOD        1             /* 1 x 10 ns = 100 Msample/s   */
   ```

3. Compila y ejecuta:

   ```bash
   ./xsct.sh -eval "setws .; app build -name ramp_app"
   ./xsct.sh run.tcl ramp
   ```

   Comprueba en la primera línea de `run.tcl` que el `Bitstream:` es el de la versión nueva.

**Predicción.** Sea *r* la fracción de palabras por ciclo que el DMA logra escribir (antes,
r ≈ 0,48). La rampa produce 1 palabra por ciclo y la FIFO aguanta 2048 de ventaja: la primera
pérdida llega en la palabra 2048 / (1 − r), y si eso pasa de 4096 (r ≥ 0,5) **no se pierde
nada**. Entonces:

| Si el culpable era… | r | Tiempo de 8 × 2 KB | Pérdidas |
|---|---|---|---|
| el crossbar compartido (S2MM como en la iteración 1, ~306 MB/s) | ~0,77 | 4096 / 0,77 ≈ **53 µs** | **0**, overflow 0 |
| otra cosa (nada cambia) | ~0,48 | ~98 µs, como antes | desde la palabra ~3953 |

Un valor intermedio también dice algo: el tiempo da *r* (r ≈ 41 µs / tiempo medido) y la primera
pérdida lo confirma. Como basta r ≥ 0,5 para no perder nada, **la medida buena es el tiempo**, no
las pérdidas.

Si nada cambia, la sospecha siguiente es el propio S2MM: ráfagas de 16 × 32 bits (64 B) y cuántas
escrituras deja pendientes a la vez; eso se ve en su configuración y en el HDL del IP.

#### Resultado en la placa (`mcdma_ramp-v0.0.1-4E5897B`, periodo 1)

```
GPIO at 0x41200000: ctrl 0x00010000, overflow counters 0x00000000
RX ch1: 8/8 descriptors completed, 0 wrong              (TUSER 0..7, status 0x8C000000)
after 50343 us: ramp 1 overflow 255, packets dropped by S2MM: ch1 4908, total 4908
8 packets in 88 us (ramp alone: 40 us at 10 ns per sample)
first words: 0x10000000 0x10000001 0x10000002 ... last 0x100011FD
  word 3586: sample 3587, expected 3586 (1 lost)
  word 3587: sample 3589, expected 3588 (1 lost)
  ...                                                   (una sí, una no, hasta el final)
check_data ch1: 4096 words, 0 foreign, 510 gaps, 510 samples lost
```

**Ni lo uno ni lo otro: 88 µs.** Pero la forma de las pérdidas cambió, y eso dice más que el tiempo
(la causa del cambio está en la sección siguiente: no era la memoria):

| | A (crossbar compartido) | A' (HP0 separado) |
|---|---|---|
| Tiempo de 8 × 2 KB | 98 µs | 88 µs |
| Primera pérdida | palabra 3953 | palabra 3586 |
| Patrón | **16 pasan, ~19 se pierden** (a ráfagas) | **una pasa, una se pierde** (parejo) |
| Ritmo sostenido de salida de la FIFO | ~0,46 palabras/ciclo (~183 MB/s) | **0,50 exacto (200 MB/s)** |
| Muestras perdidas | 188 | 510 (`0x11FD` = 4095 + 510) |

- **Antes**, el límite estaba del lado de la memoria: el S2MM aceptaba una ráfaga de 16 palabras
  y esperaba ~35 ciclos. Por eso las pérdidas iban a bloques.
- **Ahora** el límite es **exactamente 1 palabra cada 2 ciclos**, sin ráfagas. Ese ritmo parejo
  no tiene forma de memoria (la DDR escribe a ráfagas): viene de algún bloque del stream.
- **La prueba está en el contador de descartes.** Cuando se acaban los descriptores, el S2MM ya no
  escribe en la DDR: solo tira paquetes. Si el stream fuera a 1 palabra/ciclo, en 50 343 µs habrían
  pasado 9833 paquetes de 512 palabras; a 0,5, **4916**. Menos los 8 recibidos: **4908**, justo lo
  que marca el contador. Sin tocar la memoria, el stream sigue a medio ritmo.
- **¿Dónde está el ½?** No en la rampa: las primeras ~3586 palabras entraron a la FIFO a 1 por
  ciclo, sin pérdidas. Lo simulamos (abajo) y **es el switch**.

#### El ½ es el switch: se desconfiguró al editar el BD

Con `./sim/run_tb_axis_chain.sh` (en **Git Bash**, ~1 min; ver [`sim/`](../sim)) se simula la
cadena rampa (periodo 1) → FIFO 2048 en modo paquete → switch 4:1 → sumidero siempre listo, con los
IP reales de Vivado configurados como en el BD. Dos corridas, cambiando solo el arbitraje del switch:

| Arbitraje del switch | Palabras/ciclo a la salida | Huecos en la rampa | Overflow |
|---|---|---|---|
| *Arbitrate on TLAST* = Yes, *Max transfers* = 0 (lo que pide la guía) | **0,998** | 0 | 0 |
| *Arbitrate on TLAST* = No, *Max transfers* = 1 (valor por defecto del IP) | **0,500** | 8656 | 255 |

Arbitrando en cada palabra, el switch gasta un ciclo en re-arbitrar tras cada transferencia,
aunque solo haya una entrada con datos: **1 palabra de cada 2**, el mismo ritmo exacto de la placa.
Y el `.bd` dice cuál tenía el bitstream de A': en el commit `6aab0c7` (separar HP0) el switch pasó de
`ARB_ON_TLAST 1 / ARB_ON_MAX_XFERS 0` a **`0 / 1`**. Editar el BD lo devolvió a sus valores por
defecto, y en la revisión del `.bd` miré el interconnect, no el switch. Además de bajar el caudal a
la mitad, así **mezclaría palabras de varias rampas** en la etapa 2.

Consecuencias:

- **A' no mide lo que queríamos.** Cambió dos cosas a la vez: HP0 separado y switch a medio ritmo.
  La pregunta "¿era el crossbar compartido?" **sigue abierta**; lo que el ½ tapaba se verá al
  arreglar el switch.
- La FIFO en modo paquete **no** limita: con el switch bien, la cadena da 1 palabra por ciclo.
- Siguiente: arreglar el switch ([`05_rampas_pl.md` §5.7, paso 23](05_rampas_pl.md#paso-23--volver-a-configurar-el-arbitraje-del-switch)),
  bitstream nuevo y repetir con el mismo código: **experimento A''**.

### Experimento A'': HP0 separado y el switch bien

Mismo `main.c` que A' (periodo 1), con el bitstream del paso 23. Pasos de A' (borrar
`mcdma_ramp_platform`, `platform.tcl`, `app.tcl`, build, `run.tcl`). Predicción, ahora sin el ½:

| Si el límite de A era… | Tiempo de 8 × 2 KB | Pérdidas |
|---|---|---|
| …el crossbar compartido (ya no está) | ~53 µs (r ≈ 0,77, como la iteración 1) | 0 |
| …otra cosa del lado de la memoria | ~98 µs, como A | ~188, a ráfagas 16/19 |

Dato del IP generado por si sale lo segundo: el crossbar de `axi_mem_intercon` (64 bits, SAMD)
acepta solo **2 escrituras pendientes** por esclavo (`S00/S01_WRITE_ACCEPTANCE = 2`).

#### Resultado en la placa (`mcdma_ramp-v0.0.0-962B830-dirty`, periodo 1)

`-dirty` solo por la fecha del wrapper, que Vivado regeneró en el build (commit `748991c`). El
hardware es el del commit `962b830`.

```
RX ch1: 8/8 descriptors completed, 0 wrong              (TUSER 0..7, status 0x8C000000)
after 50343 us: ramp 1 overflow 255, packets dropped by S2MM: ch1 9785, total 9785
8 packets in 52 us (ramp alone: 40 us at 10 ns per sample)
first words: 0x10000000 0x10000001 0x10000002 ... last 0x10000FFF
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 8 packets of 2048 bytes from ramp 1, no sample lost
```

**Era el crossbar compartido.** Sale justo la primera fila de la predicción:

| | A | A' | **A''** |
|---|---|---|---|
| HP0 | crossbar 3×3 compartido | interconnect propio | interconnect propio |
| Switch | arbitra en `TLAST` | por palabra (mal) | arbitra en `TLAST` |
| Tiempo de 8 × 2 KB | 98 µs | 88 µs | **52 µs** (~315 MB/s) |
| Muestras perdidas | 188, a ráfagas 16/19 | 510, una sí / una no | **0** |
| Paquetes descartados en 50 343 µs | — | 4908 (0,5 palabras/ciclo) | **9785** (0,996 palabras/ciclo) |

- **A frente a A'':** lo único que cambia es el camino a HP0. Por el crossbar 3×3, compartido con
  GP0 y los AXI4-Lite, el S2MM escribía a ~180 MB/s. Con su propio interconnect escribe más rápido
  que la rampa: los 8 paquetes salen sin perder una muestra. Los ~52 µs son 41 µs de rampa, más los
  ~5 µs que la FIFO en modo paquete retiene el primer paquete (512 ciclos), más lo que el S2MM tarda
  en vaciarse a la DDR. Es lo mismo que medía la iteración 1 (~306 MB/s).
- **Los 9785 descartes** son el stream a ritmo completo cuando no hay descriptores: (9785 + 8) ×
  512 palabras en 50 343 µs = **0,996 palabras/ciclo**, como la simulación (0,998). Los poquitos
  ciclos que se pierden son los cambios de paquete en la FIFO y el switch.
- **El `overflow 255` no es de los 8 paquetes** (0 huecos): la rampa lo cuenta en los 50 ms
  siguientes, con el stream a 0,996 < 1, y satura en 255. Con periodo 1 no hay margen; con
  periodo 2 (200 MB/s por rampa) sí lo hay.
- Para la etapa 2 (4 rampas), el techo es el stream del S2MM: 400 MB/s en total. Con periodo P,
  las cuatro juntas dan 1600/P MB/s, así que con P ≥ 4 caben.

## Checklist

- [x] `./xsct.sh platform.tcl ramp` y `./xsct.sh app.tcl ramp` crean `mcdma_ramp_platform` y `ramp_app`.
- [x] Etapa 1: 8/8 descriptores, `status 0x8C000000`, `TID 1 TDEST 0`, `TUSER 0..7`.
- [x] Etapa 1: 4096 palabras continuas, 0 gaps, overflow 0, 4107 µs (rampa sola 4096 µs).
- [x] Experimento B: 90 paquetes descartados en 50 344 µs (98 hechos − 8 con descriptor), overflow 0;
      repetido en la Z1 (50 343 µs, 90).
- [x] Experimento A (periodo 1): 98 µs, 188 muestras perdidas desde la palabra 3953, S2MM a ~180 MB/s.
- [x] Experimento A' (periodo 1, HP0 con interconnect propio): 88 µs, 510 pérdidas una sí / una no
      desde la palabra 3586, 4908 paquetes descartados → el stream va a 0,5 palabras/ciclo exactas.
- [x] El ½ del stream: simulación de la cadena → el switch arbitraba en cada palabra (0,500 frente a
      0,998); se desconfiguró en `6aab0c7`.
- [x] Experimento A'' (switch arreglado, HP0 separado, periodo 1): 52 µs, 0 muestras perdidas,
      9785 descartes (0,996 palabras/ciclo) → el límite de A era el crossbar compartido.
