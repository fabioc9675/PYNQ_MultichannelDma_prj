# 6. Iteración 2 en Vitis: las rampas del PL llegan a la DDR

Hardware: [guía 5](05_rampas_pl.md) (`mcdma_ramp`, XSA `Products/mcdma_ramp_bd_wrapper.xsa`).
La aplicación nueva es **`ramp_app`**, en el mismo workspace `Vitis/` que `mcdma_app`, que no se
toca. El código va por etapas, como en la [guía 3](03_vitis_baremetal.md): la etapa 1 es un
programa completo que creas en `Vitis/ramp_app/src/main.c`; las siguientes son cambios numerados.

| Etapa | Qué aprende | Estado |
|---|---|---|
| 1 | Una rampa (canal 1) por polling: control por GPIO, continuidad, sideband, paquetes descartados, caudal | ✅ verificada en la placa |
| 2 | Las 4 rampas a la vez: el switch reparte por `TDEST`, cada una en su canal; caudal real del S2MM | ✅ verificada en la placa |
| 3 | Streaming continuo: anillo de descriptores re-armado en la interrupción; caudal máximo sin overflow | ✅ verificada en la placa |

Diferencia de fondo con la iteración 1: allí el PS decidía **cuándo** salían los datos (al
arrancar el MM2S). Aquí los datos nacen solos en el PL a su ritmo, y el PS solo puede tener
**descriptores listos a tiempo**. Si un paquete llega a un canal **sin descriptores**, el S2MM
**lo descarta entero y lo cuenta** (*packet drop*): no frena el stream, para no bloquear a los
demás canales. La rampa solo pierde muestras (`overflow`) si el DMA no da abasto en conjunto.

## 6.0 Plataforma y aplicación

`platform.tcl`, `app.tcl` y `run.tcl` aceptan un argumento: sin nada son los de la iteración 1
(`mcdma`); con **`ramp`** usan el XSA de las rampas. En **Git Bash**, desde `Vitis/`:

```bash
rm -rf mcdma_ramp_platform    # solo si ya existía y el XSA cambió
./xsct.sh platform.tcl ramp   # crea mcdma_ramp_platform/ desde Products/mcdma_ramp_bd_wrapper.xsa
./xsct.sh app.tcl ramp        # crea ramp_app (Empty Application en C)
```

- **Usa siempre `./xsct.sh`**: con un PATH de Windows largo, `app build` se cuelga para siempre
  sin él (ver [Vitis/README.md](../Vitis/README.md#por-qué-xsctsh)).
- **Borra la plataforma cuando cambie el XSA**: `run.tcl` programa el primer `.bit` que encuentra
  en `mcdma_ramp_platform/hw`, y el nombre del `.bit` lleva la versión.
- `app.tcl` crea `ramp_app/src/` con `lscript.ld` y sin `main.c`: ese archivo lo creas tú.

Datos del hardware (`xparameters.h` del BSP):

| Qué | Macro | Valor |
|---|---|---|
| MCDMA: base / device ID | `XPAR_MCDMA_0_BASEADDR` / `XPAR_MCDMA_0_DEVICE_ID` | `0x43C0_0000` / 0 |
| MM2S incluido | `XPAR_MCDMA_0_INCLUDE_MM2S` | **0** (el driver lo respeta: `HasMM2S = 0`) |
| Canales S2MM | `XPAR_MCDMA_0_NUM_S2MM_CHANNELS` | 4 |
| IRQ S2MM canal 1..4 | `XPAR_FABRIC_MCDMA_0_S2MM_CH1_INTROUT_VEC_ID` … | **61..64** |
| AXI GPIO: base / device ID | `XPAR_GPIO_0_BASEADDR` / `XPAR_GPIO_0_DEVICE_ID` | `0x4120_0000` / 0 |
| GPIO de dos canales | `XPAR_GPIO_0_IS_DUAL` | 1 |

Compilar y ejecutar (placa en JTAG, terminal serie a 115200 abierto):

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
3. **Después** arranca la rampa 1 con periodo 100 (1 Msps): escribe `0x00640001` en el GPIO
   (periodo `0x64` en `[31:16]`, enable en el bit 0). Los datos de un ADC no esperan: si la rampa
   arrancara antes que los descriptores, sus primeros paquetes se perderían.
4. Espera por polling a que los 8 descriptores se completen, sin imprimir nada mientras tanto
   (una línea de UART tarda ~6 ms, más que toda la transferencia), y apunta el tiempo.
5. Lee el contador `overflow` de la rampa y la para.
6. Imprime cada descriptor (bytes, estado, `TID`, `TDEST`, `TUSER`) y revisa los datos: las
   4096 palabras deben ser `0x1000_0000`, `0x1000_0001`, … `0x1000_0FFF`, sin un solo salto.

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

Lo nuevo respecto a la iteración 1:

- **`xgpio.h`**: `XGpio_Initialize`, `XGpio_DiscreteWrite(&Gpio, 1, ctrl)` y
  `XGpio_DiscreteRead(&Gpio, 2)`. El sentido de cada canal ya lo fija el hardware, así que no hace
  falta `XGpio_SetDataDirection`.
- **`CTRL_WORD(en, per)`** arma el registro de control de la guía 5.
- **Comprobación por continuidad**: no hay buffer TX con qué comparar; cada palabra debe ser la
  anterior + 1. Una palabra sin el canal en `[31:28]` (por ejemplo `0xDEADBEEF`, el relleno inicial
  del buffer) es una palabra que el DMA nunca escribió.
- **`TUSER` = número de paquete** de la rampa: el descriptor *i* debe traer el paquete *i*.

### Salida en la placa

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

- **`status 0x8C000000`**: Cmplt (bit 31) + RXSOF (27) + RXEOF (26): cada paquete cayó entero en
  un descriptor. `XMCDMA_BD_STS_ALL_MASK` (`0xFC000000`) deja fuera los bytes; por eso van aparte,
  con `GetActualLength`.
- **4107 µs, y la rampa sola son 4096 µs**: el tiempo lo pone la rampa. Los 11 µs de más son la
  latencia del último paquete: la FIFO en modo paquete lo retiene hasta su `TLAST` y lo reenvía en
  512 ciclos (5 µs), y el S2MM lo escribe en la DDR.
- **`overflow 0`** y **0 gaps**: a 4 MB/s sobra todo.
- **`CSR 0x00000002`**: Idle. **`CHEN 0x1`**: solo el canal 1, como tras el reset.
- **`ch1 SR 0x00010131`**: el bit 4 (`0x10`) es **`XMCDMA_IRQ_PKTDROP_MASK`**: el S2MM **descartó
  paquetes**. Tras los 8 descriptores la rampa siguió mandando, y el canal 1 ya no tenía dónde
  ponerlos. En el HDL del IP (`axi_mcdma_s2mm_tdest`), al empezar cada paquete el S2MM mira su
  canal: si está deshabilitado, sin descriptores o con el DMA parado, **descarta el paquete** y
  suma 1 a un contador. El experimento B lo cuenta.
- Los canales 2..4 siguen en sus valores de reset (`CR 0x00010100`, `SR 0x00010101`).

### Experimento B: ¿dónde fueron los paquetes 9, 10, 11…?

El S2MM tiene dos contadores de paquetes descartados (`xmcdma_hw.h`):

| Registro | Offset (desde la base S2MM, `+0x500`) | Qué cuenta |
|---|---|---|
| `XMCDMA_CPKTDROP_OFFSET` | `0x14` | todos los canales |
| `XMCDMA_PKTDROP_OFFSET` | `0x58 + (n − 1) · 0x40` | el canal *n* (junto a su CR `0x40` y SR `0x44`) |

En `main`, paso 6, **reemplaza** la línea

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

Salida en la placa (periodo 100; el resto, igual que arriba):

```
RX ch1: 8/8 descriptors completed, 0 wrong
after 50344 us: ramp 1 overflow 0, packets dropped by S2MM: ch1 90, total 90
8 packets in 4107 us (ramp alone: 4096 us at 1000 ns per sample)
...
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 8 packets of 2048 bytes from ramp 1, no sample lost
```

- **La cuenta cierra exacta.** En 50 344 µs (casi todo imprimiendo descriptores por la UART) la
  rampa terminó ⌊50 344 / 512⌋ = **98 paquetes**: 8 con descriptor + **90 descartados**.
- **Total = ch1**: el contador común es la suma de los de canal, y solo el 1 recibió stream.
- **`overflow 0`** con 90 paquetes tirados: el S2MM descarta el paquete entero a la velocidad del
  stream, sin frenar `TREADY`, así que la rampa no se entera.

Esto cambia la etapa 3: si el PS no re-arma descriptores a tiempo, se pierden **paquetes enteros**
(contador de *packet drop*), no muestras sueltas, y un salto en `TUSER` entre dos descriptores dice
**cuántos** y **cuáles**. El `overflow` de la rampa solo mide si el ancho de banda alcanza.

### Experimento A: la rampa a toda velocidad

Con el bloque del experimento B puesto, cambia el periodo a 1 (una muestra por ciclo = **400
MB/s**, el máximo del stream de 32 bits):

```c
#define RAMP_PERIOD        1             /* 1 x 10 ns = 100 Msample/s   */
```

La rampa sola tarda 41 µs en sacar los 16 KB. La pregunta es si el S2MM los escribe en la DDR a ese
ritmo. Basta con que drene la mitad (r ≥ 0,5 palabras/ciclo): la FIFO aguanta 2048 palabras de
ventaja, y la primera pérdida llegaría en la palabra 2048 / (1 − r) ≥ 4096.

Salida en la placa:

```
GPIO at 0x41200000: ctrl 0x00010000, overflow counters 0x00000000
RX ch1: 8/8 descriptors completed, 0 wrong              (TUSER 0..7, status 0x8C000000)
after 50343 us: ramp 1 overflow 255, packets dropped by S2MM: ch1 9785, total 9785
8 packets in 52 us (ramp alone: 40 us at 10 ns per sample)
first words: 0x10000000 0x10000001 0x10000002 ... last 0x10000FFF
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 8 packets of 2048 bytes from ramp 1, no sample lost
```

- **52 µs y 0 muestras perdidas** (~315 MB/s, como el S2MM de la iteración 1). Los 52 µs son
  41 µs de rampa, ~5 µs que la FIFO retiene el primer paquete y lo que tarda el S2MM en vaciarse.
- **Los 9785 descartes** miden el stream cuando no hay descriptores: (9785 + 8) × 512 palabras en
  50 343 µs = **0,996 palabras/ciclo**, prácticamente el máximo.
- **El `overflow 255` no afecta a los 8 paquetes** (0 huecos). Se acumula en los 50 ms
  siguientes: la rampa saca 1 palabra/ciclo y el stream acepta 0,996, y el contador satura en 255.

**Si sale peor, el patrón de pérdidas dice la causa** (las dos nos pasaron):

| Lo que ves | Causa | Arreglo |
|---|---|---|
| ~98 µs; desde la palabra ~3950 pasan 16 palabras y se pierden ~19, a ráfagas | S2MM y SG comparten el crossbar de los registros: el S2MM escribe a ~180 MB/s | `axi_mem_intercon` propio ([guía 5, paso 11](05_rampas_pl.md#paso-11--buses-axi-relojes-y-resets)) |
| ~88 µs; se pierde **una muestra sí y otra no**; los descartes dan 0,5 palabras/ciclo | El switch arbitra en cada palabra (valores por defecto del IP) | Arbitrar en `TLAST` ([guía 5, paso 12](05_rampas_pl.md#paso-12--configurar-el-switch)); `./sim/run_tb_axis_chain.sh` lo reproduce |

Para la etapa 2: el S2MM escribe a ~315 MB/s y las cuatro rampas juntas dan 1600/P MB/s, así que
con **P ≥ 6** debería caber todo.

## 6.2 Etapa 2: las cuatro rampas a la vez

### Qué hace

Lo mismo que la etapa 1, pero con los cuatro canales:

1. Arma **8 descriptores en cada canal** (1..4), cada uno con su zona de descriptores y de datos.
   `XMcDma_ChanToHw` también enciende el bit del canal en `CHEN`, que tras el reset solo tenía el 1.
2. Arranca **las cuatro rampas con una sola escritura** del GPIO (`enable = 0xF`): empiezan en el
   mismo ciclo.
3. Hace polling de los cuatro canales por turnos, sin imprimir, y apunta **cuándo** termina cada
   uno y **en qué orden** llegan los paquetes.
4. Lee `overflow` y los contadores de paquetes descartados, y **para las rampas antes de imprimir
   nada**. En la etapa 1 el bloque del experimento B imprimía antes de parar, y la rampa siguió
   ~50 ms sacando paquetes que se descartaron.
5. Imprime y revisa, canal por canal: `TID` = canal, `TDEST` = canal − 1, `TUSER` 0..7, y datos
   continuos con el canal en `[31:28]`.

Lo que se prueba es el **switch**: reparte por `TDEST`, y cada canal recibe solo su rampa, en
paquetes enteros. El S2MM no tiene *scheduler* (el WRR de la iteración 1 era del MM2S): el orden
de llegada lo decide el *round-robin* del switch, paquete a paquete.

### Los cambios

Parte del `main.c` de la etapa 1 **con el bloque del experimento B**. `setup_rx`, `check_data`
(salvo una línea) y `ramp_overflow` no cambian.

**Cambio 1 — Constantes.** Reemplaza la línea de `RAMP_CH` por estas dos, y vuelve a poner
`RAMP_PERIOD` en **100**:

```c
#define NUM_RAMPS          4             /* ramps = S2MM channels 1..4  */
#define RAMP_MASK          ((1U << NUM_RAMPS) - 1)
```

```c
#define RAMP_PERIOD        100           /* 100 x 10 ns = 1 Msample/s   */
```

Si quieres, cambia también el comentario de cabecera por el del archivo completo (abajo).

**Cambio 2 — Variables globales y prototipos.** Reemplaza el bloque que va desde
`static XMcdma Mcdma;` hasta el último prototipo (`print_regs`), incluida la variable `t_last`, por:

```c
static XMcdma Mcdma;
static XGpio  Gpio;

static int setup_rx(XMcdma *dma, int ch);
static int wait_all(XMcdma *dma, int expected);
static int report_rx(int ch, int expected);
static int check_data(int ch);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_order(void);
static void print_regs(XMcdma *dma);

static XTime TDone[NUM_RAMPS + 1];       /* when channel ch got its last packet */
```

**Cambio 3 — `main` completo.** Reemplaza toda la función `main` por esta:

```c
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
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS) {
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

    /* 3. RX of the four channels BEFORE the ramps */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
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
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        ovf[ch] = ramp_overflow(ch);
        drops[ch] = pkt_drops(&Mcdma, ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    if (status != XST_SUCCESS) {
        print_regs(&Mcdma);
        return XST_FAILURE;
    }

    /* 7. Descriptors of each channel, and in which order they arrived */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (report_rx(ch, NUM_PKTS) != XST_SUCCESS) {
            bad++;
        }
    }
    print_order();

    /* 8. Times and counters */
    t_last = t0;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        xil_printf("ch%d: last packet at %d us, ramp overflow %d, packets dropped %d\r\n",
                   ch, (int)((TDone[ch] - t0) / (COUNTS_PER_SECOND / 1000000U)),
                   (int)ovf[ch], (int)drops[ch]);
        if (TDone[ch] > t_last) {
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
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            bad++;
        }
    }

    if (bad) {
        xil_printf("FAIL: %d checks failed\r\n", bad);
        return XST_FAILURE;
    }
    xil_printf("PASS: %d ramps x %d packets of %d bytes, each in its channel, no sample lost\r\n",
               NUM_RAMPS, NUM_PKTS, PKT_BYTES);
    return XST_SUCCESS;
}
```

**Cambio 4 — De `wait_rx` a `wait_all`.** Reemplaza el bloque de `wait_rx`, con su comentario y
sus tres arreglos `RxSts`, `RxSb` y `RxLen`, por este. Los arreglos pasan a tener una fila por
canal. `wait_all` solo recoge, y la parte que imprimía y revisaba pasa a `report_rx`:

```c
/* ---------------------------------------------------------------------- */
/* Poll the four RX channels in turn until each one has 'expected'         */
/* completed descriptors. Only store status, sideband and arrival order    */
/* here: printing waits until the end.                                     */
/* ---------------------------------------------------------------------- */
static u32 RxSts[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxSb[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxLen[NUM_RAMPS + 1][NUM_PKTS];
static int RxDone[NUM_RAMPS + 1];
static u8  Order[NUM_RAMPS * NUM_PKTS];  /* channel of each packet, in arrival order */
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

    while (pending > 0) {
        got = 0;
        for (ch = 1; ch <= NUM_RAMPS; ch++) {
            if (RxDone[ch] >= expected) {
                continue;
            }
            chan = XMcdma_GetMcdmaRxChan(dma, ch);
            n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);
            if (n <= 0) {
                continue;
            }

            bd = bd_first;
            for (i = 0; i < n; i++) {
                int k = RxDone[ch] + i;

                if (k < expected) {
                    RxSts[ch][k] = XMcDma_BdGetSts(bd);
                    RxSb[ch][k]  = XMcDma_GetBdSbandStats(bd);
                    RxLen[ch][k] = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
                    Order[NumOrder++] = (u8)ch;
                }
                bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
            }

            if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
                xil_printf("RX ch%d: BdChainFree failed\r\n", ch);
                return XST_FAILURE;
            }
            RxDone[ch] += n;
            if (RxDone[ch] >= expected) {
                XTime_GetTime(&TDone[ch]);
                pending--;
            }
            got = 1;
        }

        if (!got && --timeout == 0) {
            xil_printf("TIMEOUT:");
            for (ch = 1; ch <= NUM_RAMPS; ch++) {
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

    for (i = 0; i < expected; i++) {
        u32 sts = RxSts[ch][i];
        u32 tid = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
        u32 tdest = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
        u32 tuser = RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

        xil_printf("RX ch%d BD %d: %d bytes, status 0x%08x, TID %d TDEST %d TUSER %d\r\n",
                   ch, i, RxLen[ch][i], sts & XMCDMA_BD_STS_ALL_MASK, tid, tdest, tuser);

        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK) ||
            RxLen[ch][i] != PKT_BYTES ||
            tid != (u32)ch || tdest != (u32)(ch - 1) || tuser != (u32)i) {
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
    for (i = 0; i < NumOrder; i++) {
        xil_printf(" %d", Order[i]);
    }
    xil_printf("\r\n");
}
```

**Cambio 5 — `check_data`.** Con cuatro canales, la línea de las primeras palabras dice de qué
canal son. Cambia ese `xil_printf` por:

```c
    xil_printf("ch%d first words: 0x%08x 0x%08x 0x%08x ... last 0x%08x\r\n",
               ch, rx[0], rx[1], rx[2], rx[NUM_PKTS * PKT_WORDS - 1]);
```

**Cambio 6 — `pkt_drops`.** Debajo de `ramp_overflow`, añade:

```c
/* Packets the S2MM dropped in channel ch because it had no descriptors */
static u32 pkt_drops(XMcdma *dma, int ch)
{
    UINTPTR rx = dma->Config.BaseAddress + XMCDMA_RX_OFFSET;

    return XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + (ch - 1) * XMCDMA_NXTCHAN_OFFSET);
}
```

**Cambio 7 — `print_regs`.** Reemplázala por esta versión, que añade los paquetes descartados
(total y por canal):

```c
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
    for (ch = 1; ch <= 4; ch++) {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: S2MM CR 0x%08x SR 0x%08x, dropped %d\r\n", ch,
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off),
                   (int)XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + off));
    }
}
```

<details>
<summary>main.c completo de la etapa 2</summary>

```c
/*
 * AXI MCDMA, iteration 2 - Stage 2: the four PL ramps at once (polling)
 *
 * axis_ramp (CHANNEL 1..4) -> packet FIFOs -> AXIS switch (routes by TDEST)
 *   -> MCDMA S2MM ch1..4 -> DDR
 * Each ramp is a fake ADC: one 32-bit sample every RAMP_PERIOD clock cycles
 * (10 ns each), packets of PKT_WORDS samples. Word = ch << 28 | sample number,
 * TUSER = packet number, TID = ch, TDEST = ch - 1.
 * The PS arms NUM_PKTS receive descriptors in each channel, starts the four
 * ramps with one GPIO write, polls the four channels and checks that every
 * channel got its own ramp, complete.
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

#define NUM_RAMPS          4             /* ramps = S2MM channels 1..4  */
#define RAMP_MASK          ((1U << NUM_RAMPS) - 1)
#define BDS_PER_CHAN       16            /* descriptors in the chain    */
#define NUM_PKTS           8             /* packets to receive per ch.  */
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

static int setup_rx(XMcdma *dma, int ch);
static int wait_all(XMcdma *dma, int expected);
static int report_rx(int ch, int expected);
static int check_data(int ch);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_order(void);
static void print_regs(XMcdma *dma);

static XTime TDone[NUM_RAMPS + 1];       /* when channel ch got its last packet */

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
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS) {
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

    /* 3. RX of the four channels BEFORE the ramps */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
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
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        ovf[ch] = ramp_overflow(ch);
        drops[ch] = pkt_drops(&Mcdma, ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    if (status != XST_SUCCESS) {
        print_regs(&Mcdma);
        return XST_FAILURE;
    }

    /* 7. Descriptors of each channel, and in which order they arrived */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (report_rx(ch, NUM_PKTS) != XST_SUCCESS) {
            bad++;
        }
    }
    print_order();

    /* 8. Times and counters */
    t_last = t0;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        xil_printf("ch%d: last packet at %d us, ramp overflow %d, packets dropped %d\r\n",
                   ch, (int)((TDone[ch] - t0) / (COUNTS_PER_SECOND / 1000000U)),
                   (int)ovf[ch], (int)drops[ch]);
        if (TDone[ch] > t_last) {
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
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (check_data(ch) != XST_SUCCESS) {
            bad++;
        }
    }

    if (bad) {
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
/* Poll the four RX channels in turn until each one has 'expected'         */
/* completed descriptors. Only store status, sideband and arrival order    */
/* here: printing waits until the end.                                     */
/* ---------------------------------------------------------------------- */
static u32 RxSts[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxSb[NUM_RAMPS + 1][NUM_PKTS];
static u32 RxLen[NUM_RAMPS + 1][NUM_PKTS];
static int RxDone[NUM_RAMPS + 1];
static u8  Order[NUM_RAMPS * NUM_PKTS];  /* channel of each packet, in arrival order */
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

    while (pending > 0) {
        got = 0;
        for (ch = 1; ch <= NUM_RAMPS; ch++) {
            if (RxDone[ch] >= expected) {
                continue;
            }
            chan = XMcdma_GetMcdmaRxChan(dma, ch);
            n = XMcdma_BdChainFromHW(chan, BDS_PER_CHAN, &bd_first);
            if (n <= 0) {
                continue;
            }

            bd = bd_first;
            for (i = 0; i < n; i++) {
                int k = RxDone[ch] + i;

                if (k < expected) {
                    RxSts[ch][k] = XMcDma_BdGetSts(bd);
                    RxSb[ch][k]  = XMcDma_GetBdSbandStats(bd);
                    RxLen[ch][k] = XMcDma_BdGetActualLength(bd, chan->MaxTransferLen);
                    Order[NumOrder++] = (u8)ch;
                }
                bd = (XMcdma_Bd *)XMcdma_BdChainNextBd(chan, bd);
            }

            if (XMcdma_BdChainFree(chan, n, bd_first) != XST_SUCCESS) {
                xil_printf("RX ch%d: BdChainFree failed\r\n", ch);
                return XST_FAILURE;
            }
            RxDone[ch] += n;
            if (RxDone[ch] >= expected) {
                XTime_GetTime(&TDone[ch]);
                pending--;
            }
            got = 1;
        }

        if (!got && --timeout == 0) {
            xil_printf("TIMEOUT:");
            for (ch = 1; ch <= NUM_RAMPS; ch++) {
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

    for (i = 0; i < expected; i++) {
        u32 sts = RxSts[ch][i];
        u32 tid = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TID_MASK) >> 24;
        u32 tdest = (RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16;
        u32 tuser = RxSb[ch][i] & XMCDMA_BD_SIDEBAND_STS_TUSER_MASK;

        xil_printf("RX ch%d BD %d: %d bytes, status 0x%08x, TID %d TDEST %d TUSER %d\r\n",
                   ch, i, RxLen[ch][i], sts & XMCDMA_BD_STS_ALL_MASK, tid, tdest, tuser);

        if ((sts & XMCDMA_BD_STS_ALL_ERR_MASK) ||
            !(sts & XMCDMA_BD_STS_COMPLETE_MASK) ||
            RxLen[ch][i] != PKT_BYTES ||
            tid != (u32)ch || tdest != (u32)(ch - 1) || tuser != (u32)i) {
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
    for (i = 0; i < NumOrder; i++) {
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
    for (ch = 1; ch <= 4; ch++) {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: S2MM CR 0x%08x SR 0x%08x, dropped %d\r\n", ch,
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off),
                   (int)XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + off));
    }
}
```

</details>

Compilado con el toolchain de Vitis contra el BSP de `mcdma_ramp_platform`, sin warnings con
`-Wall -Wextra`, y verificado en la placa.

### Salida en la placa

Con `RAMP_PERIOD` 100:

```
=== Iteration 2, stage 2: 4 PL ramps -> S2MM ch1..4 (polling) ===
MCDMA at 0x43C00000: MM2S no, S2MM yes with 4 channels
GPIO at 0x41200000: ctrl 0x00640000, overflow counters 0x00000000
RX ch1: BDs at 0x10010000, buffers at 0x12000000, 8 armed
RX ch2: BDs at 0x10011000, buffers at 0x12100000, 8 armed
RX ch3: BDs at 0x10012000, buffers at 0x12200000, 8 armed
RX ch4: BDs at 0x10013000, buffers at 0x12300000, 8 armed
RX ch1 BD 0: 2048 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 0
...
RX ch1 BD 7: 2048 bytes, status 0x8C000000, TID 1 TDEST 0 TUSER 7
RX ch1: 8/8 descriptors completed, 0 wrong
RX ch2 BD 0: 2048 bytes, status 0x8C000000, TID 2 TDEST 1 TUSER 0
...
RX ch4 BD 7: 2048 bytes, status 0x8C000000, TID 4 TDEST 3 TUSER 7
RX ch4: 8/8 descriptors completed, 0 wrong
arrival order: 1 3 4 2 1 3 4 2 1 3 4 2 1 3 4 2 1 3 4 2 1 3 4 2 1 3 4 2 1 3 4 2
ch1: last packet at 4103 us, ramp overflow 0, packets dropped 0
ch2: last packet at 4120 us, ramp overflow 0, packets dropped 0
ch3: last packet at 4108 us, ramp overflow 0, packets dropped 0
ch4: last packet at 4114 us, ramp overflow 0, packets dropped 0
counters read at 4120 us, then the ramps were stopped
32 packets (64 KB) in 4120 us (ramps alone: 4096 us at 1000 ns per sample): 15 MB/s
S2MM: CCR 0x00010101 CSR 0x00000002 CHEN 0x0000000F ERR 0x00000000, dropped 4
ch1: S2MM CR 0x00010101 SR 0x00010131, dropped 1
ch2: S2MM CR 0x00010101 SR 0x00010131, dropped 1
ch3: S2MM CR 0x00010101 SR 0x00010131, dropped 1
ch4: S2MM CR 0x00010101 SR 0x00010131, dropped 1
ch1 first words: 0x10000000 0x10000001 0x10000002 ... last 0x10000FFF
check_data ch1: 4096 words, 0 foreign, 0 gaps, 0 samples lost
...
ch4 first words: 0x40000000 0x40000001 0x40000002 ... last 0x40000FFF
check_data ch4: 4096 words, 0 foreign, 0 gaps, 0 samples lost
PASS: 4 ramps x 8 packets of 2048 bytes, each in its channel, no sample lost
```

Qué mirar:

- **Cada canal tiene su rampa**: `TID`/`TDEST`/`TUSER` y el nibble alto de los datos. Si los
  canales 2..4 no llegan (*TIMEOUT* con `ch1 8/8`), el switch está descartando por `TDEST`
  (*High TDEST* en 0, [guía 5, paso 12](05_rampas_pl.md#paso-12--configurar-el-switch)).
  Palabras de otro canal en medio de un buffer (`foreign`) indicarían que el switch no arbitra en
  `TLAST`.
- **El orden `1 3 4 2`, siempre el mismo.** Las cuatro rampas cierran el paquete *k* en el mismo
  ciclo, las cuatro FIFO lo sueltan a la vez y el switch los pasa uno detrás de otro. Cada paquete
  tarda 512 ciclos (~5 µs), y por eso los canales acaban escalonados ~5–6 µs en ese mismo orden
  (4103, 4108, 4114, 4120 µs). Yo esperaba `1 2 3 4`, pero el *round-robin* del switch
  (`axis_switch_v1_1_27_arb_rr`) no es un puntero que pasa al siguiente puerto. Gira un contador y
  una tabla de prioridades **en cada ciclo en que está libre**, así que quién gana depende del
  ciclo en que llegan las peticiones. Como las rampas son síncronas, ese ciclo se repite en cada
  ronda y el orden también. Lo que importa sí se cumple: es justo (un paquete de cada canal por
  ronda) y ninguno se cuela en medio de otro.
- **Descartados: 0 al leer, 1 por canal al final.** Al leer los contadores ninguna rampa había
  terminado su 9.º paquete. Al quitarles el enable lo terminan (no dejan paquetes a medias), y
  ese paquete llega a un canal sin descriptores: se descarta. Por eso el SR tiene el bit de
  `PKTDROP` (`0x10`).
- **`CHEN 0xF`**: los cuatro canales encendidos por `ChanToHw`.

### Experimento C: bajar el periodo

Las cuatro rampas juntas producen 1600/P MB/s. Con 64 KB en vuelo, este experimento mide **cuánto
escribe el S2MM de verdad**: la latencia del primer paquete pesa poco. Prueba `RAMP_PERIOD` 4, 3,
2 y 1, y apunta tiempo, MB/s y pérdidas.

La predicción usa r = palabras por ciclo que el S2MM escribe en total; en la etapa 1, ~0,79
(~315 MB/s). Mientras todos los canales tienen paquetes esperando, el switch reparte por turnos y
cada canal drena r/4. La FIFO de un canal (2048 palabras) se llena si la rampa le saca 2048 de
ventaja antes de terminar sus 4096 palabras, es decir, si **r · P < 2**. Con r ≈ 0,79:

| `RAMP_PERIOD` | Rampas solas | Tiempo esperado | Pérdidas esperadas |
|---|---|---|---|
| 4 (400 MB/s) | 164 µs | ~210 µs (lo pone el S2MM) | 0 |
| 3 (533 MB/s) | 123 µs | ~210 µs | 0 |
| 2 (800 MB/s) | 82 µs | ~210 µs | sí, en los 4 canales, desde la palabra ~3400 |
| 1 (1600 MB/s) | 41 µs | ~210 µs | muchas (`overflow` 255), desde la palabra ~2550 |

- Con P ≤ 4 el tiempo es casi el mismo: lo marca el S2MM, no las rampas. 64 KB / tiempo da r.
  Si sale muy distinto de ~315 MB/s, cuatro canales no se comportan como uno (por ejemplo, por las
  lecturas de descriptores de cada canal).
- Con pérdidas, los paquetes siguen enteros y en su canal (`TUSER` 0..7): solo faltan muestras
  dentro, como en un ADC real.
- La frontera entre "sin pérdidas" y "con pérdidas" (r · P = 2) solo vale para ráfagas de 8
  paquetes. En streaming continuo (etapa 3) la condición es más dura: 1600/P < 315 MB/s, es decir,
  **P ≥ 6**.

#### Resultado en la placa

| `RAMP_PERIOD` | Rampas solas | Tiempo | MB/s | `overflow` | Huecos en los datos | Orden de llegada |
|---|---|---|---|---|---|---|
| 4 | 163 µs | 206 µs | 318 | 0 | 0 | `3 1 2 4`, luego `1 2 3 4` |
| 3 | 122 µs | 206 µs | 318 | 255, 244, 255, 255 | **0** | `2 4 1`, luego `2 3 4 1`… |
| 2 | 81 µs | 201 µs | 326 | 255 ×4 | ch1 0; ch2 1364, ch3 500, ch4 788 | `1 3 4`, luego `1 2 3 4` |
| 1 | 40 µs | 195 µs | 336 | 255 ×4 | 2945…5825 por canal | `2 4 1`, luego `2 3 4 1`… |

Los descriptores salen perfectos en las cuatro corridas (4 × 8, `TUSER` 0..7, 2048 bytes): se
pierden muestras dentro de los paquetes, nunca paquetes.

- **La predicción se cumple en lo grueso:** ~200 µs con P ≤ 4, sin huecos con P ≥ 3 y con huecos
  con P ≤ 2.
- **El S2MM con cuatro canales escribe a ~336 MB/s** (r ≈ 0,84 palabras/ciclo), algo más que lo
  estimado con un canal. Los MB/s suben al bajar P porque el tiempo incluye el arranque, cuando
  el S2MM aún espera a las rampas: cuanto más rápidas, antes trabaja a tope. P = 1 es la medida
  más limpia.
- **Con P = 3 hay `overflow` 255 y 0 huecos.** No es una contradicción: el contador cuenta
  muestras perdidas en **cualquier** paquete. Las rampas siguen produciendo los paquetes 9, 10…
  con las FIFO llenas de paquetes pendientes, y esas muestras se pierden en paquetes que después
  se descartan (3 a 5 por canal al final). Para saber si se perdió algo de lo recibido hay que
  mirar los datos (o `TUSER`), no solo `overflow`.
- **Con P ≤ 2 las pérdidas van en bloques y empiezan en una frontera de paquete + 3** (palabras
  2051, 2563, 3075, 3587 = 512·k + 3). El switch vacía una FIFO **paquete a paquete**: mientras
  atiende a otros canales, la FIFO de este no se vacía nada, se llena y la rampa pierde muestras
  hasta que le toca el turno. Por eso no empiezan en la palabra ~3400 que predije con un drenaje
  continuo. El +3 indica que la FIFO guarda 2048 palabras más ~3 en sus registros de salida.
- **Con P = 2, ch1 no pierde nada y ch2 es el que más pierde.** El primer turno fue `1 3 4` (ch2
  se quedó fuera), así que ch1 va siempre el primero en cada ronda y ch2 el último. El reparto es
  justo en paquetes, pero no en espera.
- **Con P = 1, dentro de un turno pasan 16 palabras y se pierden 2** (en ch1, 3 y 1 alternados).
  Cuando el switch atiende a un canal, el S2MM acepta ráfagas de 16 palabras (64 B) a
  16/18 ≈ 0,89 palabras/ciclo. La media, 0,84, es algo menor por los cambios de paquete y las
  lecturas de descriptores.
- **El orden de llegada cambia con la carga.** El primer turno depende del ciclo en que llegan las
  peticiones (como en la etapa 2). Con todas las FIFO esperando siempre, el *round-robin* da una
  vuelta ordenada (`1 2 3 4` o una rotación de ese orden).

Para la etapa 3 (streaming continuo), las cuatro rampas tienen que caber en ~336 MB/s:
1600/P < 336 da **P ≥ 5** (320 MB/s, muy justo); **P ≥ 6** (267 MB/s) deja margen.

## 6.3 Etapa 3: streaming continuo con interrupciones

### Qué hace

Hasta ahora el PS armaba 8 descriptores por canal y paraba. Un ADC de verdad no para: aquí las
cuatro rampas corren hasta que cada canal recibe **2000 paquetes** (4 MB por canal, 16 MB en
total), y el PS tiene que **devolver los descriptores a tiempo**.

1. Cada canal tiene un **anillo de 32 descriptores**, cada uno con su buffer de 2 KB.
   `XMcDma_ChanBdCreate` ya enlaza el último con el primero, y se entregan los 32 al DMA.
2. **Una interrupción por canal cada 8 paquetes** (*coalescing*, como en la iteración 1), con el
   *handler* del driver (`XMcdma_ChanIntrHandler`) y nuestro `rx_done` como *callback*.
3. `rx_done` recoge los descriptores completados, revisa cada paquete y **los devuelve enseguida**
   con el mismo buffer. Para revisar un paquete basta con su primera y su última palabra: si la
   rampa saltó muestras en cualquier punto, `última − primera` pasa de 511. Así el *handler* no
   lee 2 KB por paquete.
4. `main` solo espera. Al final para las rampas, espera 1 ms, apaga las interrupciones e imprime.

Qué cuenta cada canal:

| Contador | Qué significa |
|---|---|
| `packets missing (TUSER)` | Paquetes enteros que no llegaron: saltos en `TUSER`. Si el PS no devuelve descriptores a tiempo, el S2MM los descarta |
| `S2MM dropped` | El mismo dato, contado por el hardware. **Deben coincidir** |
| `samples lost` | Huecos en la rampa, entre paquetes y dentro de ellos. Incluye las 512 muestras de cada paquete descartado |
| `ramp overflow` | Muestras que la rampa no pudo sacar porque su FIFO estaba llena: falta ancho de banda |
| `handler` | Tiempo de CPU dentro de `rx_done` (con su parte del driver) |

Para re-armar se usa **`XMcdma_UpdateChanTDesc`**, no `XMcDma_ChanToHw`. Lo vi en el driver
(`xmcdma_intr.c`, `xmcdma_bd.c`): `XMcdma_ChanIntrHandler` marca el canal como *idle* en cada
interrupción, aunque siga funcionando. Con el canal *idle*, `ChanToHw` reescribe `CURDESC`, el
registro que el DMA está usando. `UpdateChanTDesc` (pública en `xmcdma.h`) solo mueve la cola
(`TAILDESC`), que es lo que hace falta.

### Los cambios

Parte del `main.c` de la etapa 2. `ramp_overflow`, `pkt_drops` y `print_regs` no cambian.

**Cambio 1 — Includes.** Debajo de `#include "xgpio.h"` añade:

```c
#include "xscugic.h"
#include "xil_exception.h"
```

**Cambio 2 — Constantes.** Reemplaza todo desde `#define RX_BD_SPACE_BASE` hasta `#define
CTRL_WORD`, con los comentarios de en medio, por este bloque. Cambian el anillo, el *coalescing*, la duración, las interrupciones y el
periodo (8: 4 × 50 = 200 MB/s, con margen):

```c
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_RAMPS          4             /* ramps = S2MM channels 1..4  */
#define RAMP_MASK          ((1U << NUM_RAMPS) - 1)
#define RING_BDS           32            /* descriptors (and buffers) per channel */
#define COALESCE           8             /* one interrupt every 8 packets */
#define RUN_PKTS           2000          /* packets per channel (multiple of COALESCE) */
#define PKT_WORDS          512           /* = generic PKT_WORDS in HW   */
#define PKT_BYTES          (PKT_WORDS * 4)

#define BD_CHAN_STRIDE     0x1000U
#define BUF_CHAN_STRIDE    0x100000U
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define RUN_TIMEOUT_US     5000000U      /* give up after 5 s           */
#define US(t)              ((u32)((t) / (COUNTS_PER_SECOND / 1000000U)))

/* ---------------------------------------------------------------------- */
/* Interrupts: s2mm_ch1..4_introut -> IRQ_F2P[3:0] -> GIC 61..64           */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID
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
#define RAMP_PERIOD        8             /* 4 ramps x 50 MB/s = 200 MB/s */
#define GPIO_CTRL          1
#define GPIO_STATUS        2
#define CTRL_WORD(en, per) ((((u32)(per) & 0xFFFFU) << 16) | ((u32)(en) & 0xFU))
```

**Cambio 3 — Variables globales y prototipos.** Reemplaza el bloque desde `static XMcdma Mcdma;`
hasta `static XTime TDone[...]` (justo antes de `main`) por:

```c
static XMcdma  Mcdma;
static XGpio   Gpio;
static XScuGic Intc;

static int setup_rx(XMcdma *dma, int ch);
static int setup_intr(XMcdma *dma);
static void rx_done(void *ref);
static void rx_error(void *ref, u32 mask);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_regs(XMcdma *dma);

/* Per channel results, written by the interrupt handler */
static volatile u32 RxPkts[NUM_RAMPS + 1];     /* packets received        */
static volatile u32 RxIrqs[NUM_RAMPS + 1];     /* interrupts              */
static volatile u32 RxBad[NUM_RAMPS + 1];      /* wrong status/length/sideband/channel */
static volatile u32 PktJumps[NUM_RAMPS + 1];   /* packets missing in the TUSER sequence */
static volatile u32 SamplesLost[NUM_RAMPS + 1];/* gaps in the ramp, between and inside packets */
static volatile u32 IrqTicks[NUM_RAMPS + 1];   /* time spent in the handler */
static volatile int DmaError;
static u16 NextTuser[NUM_RAMPS + 1];           /* expected TUSER of the next packet */
static u32 NextSample[NUM_RAMPS + 1];          /* expected first sample of the next packet */
```

**Cambio 4 — `main` completo.** Reemplázala por esta:

```c
int main(void)
{
    XMcdma_Config *cfg;
    XTime t0, now, t_end;
    u32 ovf[NUM_RAMPS + 1];
    u32 drops[NUM_RAMPS + 1];
    u32 us, run_us, irq_us;
    int status;
    int ch;
    int done;

    xil_printf("\r\n=== Iteration 2, stage 3: %d PL ramps -> S2MM, continuous (interrupts) ===\r\n",
               NUM_RAMPS);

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
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS) {
        xil_printf("ERROR: this is not the mcdma_ramp hardware\r\n");
        return XST_FAILURE;
    }

    /* 2. AXI GPIO: ramps stopped */
    status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: XGpio_Initialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));

    /* 3. GIC, then the rings of the four channels (with their interrupts) */
    if (setup_intr(&Mcdma) != XST_SUCCESS) {
        xil_printf("ERROR: interrupt setup failed\r\n");
        return XST_FAILURE;
    }
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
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

    do {
        XTime_GetTime(&now);
        done = 1;
        for (ch = 1; ch <= NUM_RAMPS; ch++) {
            if (RxPkts[ch] < RUN_PKTS) {
                done = 0;
            }
        }
    } while (!done && !DmaError && US(now - t0) < RUN_TIMEOUT_US);
    t_end = now;

    /* 5. Overflow counters, then stop the ramps. Wait 1 ms (they finish the
          packet in progress) and turn the interrupts off before printing */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        ovf[ch] = ramp_overflow(ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    do {
        XTime_GetTime(&now);
    } while (US(now - t_end) < 1000U);
    Xil_ExceptionDisable();

    /* 6. Results */
    run_us = US(t_end - t0);
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        drops[ch] = pkt_drops(&Mcdma, ch);      /* read once: reading clears it */
        irq_us = US(IrqTicks[ch]);
        xil_printf("ch%d: %d packets, %d IRQs, %d bad, %d packets missing (TUSER), "
                   "%d samples lost, ramp overflow %d, S2MM dropped %d, handler %d us\r\n",
                   ch, (int)RxPkts[ch], (int)RxIrqs[ch], (int)RxBad[ch], (int)PktJumps[ch],
                   (int)SamplesLost[ch], (int)ovf[ch], (int)drops[ch], (int)irq_us);
    }
    us = (u32)((u64)RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100U);
    xil_printf("%d x %d packets (%d KB) in %d us (ramps alone: %d us): %d MB/s\r\n",
               NUM_RAMPS, RUN_PKTS, NUM_RAMPS * RUN_PKTS * PKT_BYTES / 1024, (int)run_us,
               (int)us, run_us ? (int)((u64)NUM_RAMPS * RUN_PKTS * PKT_BYTES / run_us) : 0);
    irq_us = 0;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        irq_us += US(IrqTicks[ch]);
    }
    xil_printf("CPU in the handlers: %d us = %d.%d %% of the run\r\n", (int)irq_us,
               run_us ? (int)(irq_us * 100U / run_us) : 0,
               run_us ? (int)((irq_us * 1000U / run_us) % 10U) : 0);

    print_regs(&Mcdma);

    status = (done && !DmaError) ? XST_SUCCESS : XST_FAILURE;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (RxBad[ch] || PktJumps[ch] || SamplesLost[ch] || drops[ch]) {
            status = XST_FAILURE;
        }
    }
    if (!done) {
        xil_printf("TIMEOUT after %d us\r\n", (int)run_us);
    }
    if (DmaError) {
        xil_printf("DMA error interrupt\r\n");
    }
    if (status != XST_SUCCESS) {
        xil_printf("FAIL\r\n");
        return XST_FAILURE;
    }
    xil_printf("PASS: %d ramps streamed %d packets each, nothing lost\r\n", NUM_RAMPS, RUN_PKTS);
    return XST_SUCCESS;
}
```

**Cambio 5 — `setup_rx`.** Reemplázala por esta versión: anillo completo, sin relleno
`0xDEADBEEF` (la revisión ya no lo necesita) y con las interrupciones del canal:

```c
static int setup_rx(XMcdma *dma, int ch)
{
    XMcdma_ChanCtrl *chan = XMcdma_GetMcdmaRxChan(dma, ch);
    UINTPTR buf = RX_BUF_BASE(ch);
    int status;
    int i;

    XMcdma_IntrDisable(chan, XMCDMA_IRQ_ALL_MASK);

    /* ChanBdCreate links the last descriptor back to the first: a ring */
    status = XMcDma_ChanBdCreate(chan, RX_BD_BASE(ch), RING_BDS);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    for (i = 0; i < RING_BDS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Handlers, coalescing and IRQ enables. The driver refuses a delay of 0;
       with 0xFF the delay timer runs, but its interrupt (CR bit 6) stays off */
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_DONE, (void *)rx_done, chan);
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_ERROR, (void *)rx_error, chan);
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE, 0xFF) != XST_SUCCESS) {
        xil_printf("RX ch%d SetChanCoalesceDelay failed\r\n", ch);
        return XST_FAILURE;
    }
    XMcdma_IntrEnable(chan, XMCDMA_IRQ_IOC_MASK | XMCDMA_IRQ_ERROR_MASK);

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanToHw failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }
    return XST_SUCCESS;
}
```

**Cambio 6 — De polling a interrupciones.** **Borra** `wait_all`, `report_rx`, `print_order` y
`check_data`, con sus arreglos (`RxSts`, `RxSb`, `RxLen`, `RxDone`, `Order`, `NumOrder`). En su
lugar pega:

```c
/* ---------------------------------------------------------------------- */
/* GIC: one line per S2MM channel, level-sensitive, handled by the driver */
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

    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        XScuGic_SetPriorityTriggerType(&Intc, RxIrqId[ch], 0xA0, 0x1);
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler,
                                 XMcdma_GetMcdmaRxChan(dma, ch));
        if (status != XST_SUCCESS) {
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
    for (i = 0; i < n; i++) {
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
            ((sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16) != (u32)(ch - 1)) {
            RxBad[ch]++;
        }

        /* Whole packets that never arrived: a jump in TUSER */
        if (tuser != NextTuser[ch]) {
            PktJumps[ch] += (u16)(tuser - NextTuser[ch]);
        }
        NextTuser[ch] = tuser + 1;

        /* Only the cache lines of the first and the last word */
        Xil_DCacheInvalidateRange(buf, 32);
        Xil_DCacheInvalidateRange(buf + PKT_BYTES - 32, 32);
        first = w[0];
        last = w[PKT_WORDS - 1];
        if ((first >> 28) != (u32)ch || (last >> 28) != (u32)ch) {
            RxBad[ch]++;
        } else {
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

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);

        /* Give the same buffers back, in the same order, and move the tail.
           Not XMcDma_ChanToHw: the driver's interrupt handler has just marked
           the channel idle, and ChanToHw would rewrite CURDESC of a channel
           that is still running. UpdateChanTDesc only moves the tail. */
        for (i = 0; i < n; i++) {
            if (XMcDma_ChanSubmit(chan, bufs[i], PKT_BYTES) != XST_SUCCESS) {
                DmaError = 1;
            }
        }
        if (XMcdma_UpdateChanTDesc(chan) != XST_SUCCESS) {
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
```

<details>
<summary>main.c completo de la etapa 3</summary>

```c
/*
 * AXI MCDMA, iteration 2 - Stage 3: continuous streaming from the four PL ramps
 *
 * axis_ramp (CHANNEL 1..4) -> packet FIFOs -> AXIS switch (routes by TDEST)
 *   -> MCDMA S2MM ch1..4 -> DDR
 * Each channel has a ring of RING_BDS descriptors, one 2 KB buffer each.
 * The channel interrupt (one every COALESCE packets) collects the completed
 * descriptors, checks each packet (sideband, TUSER sequence, first and last
 * sample) and gives the descriptors back to the DMA at once. The ramps run
 * until every channel has received RUN_PKTS packets.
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
#define RX_BD_SPACE_BASE   0x10010000U   /* RX descriptors (S2MM)       */
#define RX_BUFFER_BASE     0x12000000U   /* received data               */

#define NUM_RAMPS          4             /* ramps = S2MM channels 1..4  */
#define RAMP_MASK          ((1U << NUM_RAMPS) - 1)
#define RING_BDS           32            /* descriptors (and buffers) per channel */
#define COALESCE           8             /* one interrupt every 8 packets */
#define RUN_PKTS           2000          /* packets per channel (multiple of COALESCE) */
#define PKT_WORDS          512           /* = generic PKT_WORDS in HW   */
#define PKT_BYTES          (PKT_WORDS * 4)

#define BD_CHAN_STRIDE     0x1000U
#define BUF_CHAN_STRIDE    0x100000U
#define RX_BD_BASE(ch)     (RX_BD_SPACE_BASE + ((ch) - 1) * BD_CHAN_STRIDE)
#define RX_BUF_BASE(ch)    (RX_BUFFER_BASE + ((ch) - 1) * BUF_CHAN_STRIDE)

#define RUN_TIMEOUT_US     5000000U      /* give up after 5 s           */
#define US(t)              ((u32)((t) / (COUNTS_PER_SECOND / 1000000U)))

/* ---------------------------------------------------------------------- */
/* Interrupts: s2mm_ch1..4_introut -> IRQ_F2P[3:0] -> GIC 61..64           */
/* ---------------------------------------------------------------------- */
#define INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID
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
#define RAMP_PERIOD        8             /* 4 ramps x 50 MB/s = 200 MB/s */
#define GPIO_CTRL          1
#define GPIO_STATUS        2
#define CTRL_WORD(en, per) ((((u32)(per) & 0xFFFFU) << 16) | ((u32)(en) & 0xFU))

static XMcdma  Mcdma;
static XGpio   Gpio;
static XScuGic Intc;

static int setup_rx(XMcdma *dma, int ch);
static int setup_intr(XMcdma *dma);
static void rx_done(void *ref);
static void rx_error(void *ref, u32 mask);
static u32 ramp_overflow(int ch);
static u32 pkt_drops(XMcdma *dma, int ch);
static void print_regs(XMcdma *dma);

/* Per channel results, written by the interrupt handler */
static volatile u32 RxPkts[NUM_RAMPS + 1];     /* packets received        */
static volatile u32 RxIrqs[NUM_RAMPS + 1];     /* interrupts              */
static volatile u32 RxBad[NUM_RAMPS + 1];      /* wrong status/length/sideband/channel */
static volatile u32 PktJumps[NUM_RAMPS + 1];   /* packets missing in the TUSER sequence */
static volatile u32 SamplesLost[NUM_RAMPS + 1];/* gaps in the ramp, between and inside packets */
static volatile u32 IrqTicks[NUM_RAMPS + 1];   /* time spent in the handler */
static volatile int DmaError;
static u16 NextTuser[NUM_RAMPS + 1];           /* expected TUSER of the next packet */
static u32 NextSample[NUM_RAMPS + 1];          /* expected first sample of the next packet */

int main(void)
{
    XMcdma_Config *cfg;
    XTime t0, now, t_end;
    u32 ovf[NUM_RAMPS + 1];
    u32 drops[NUM_RAMPS + 1];
    u32 us, run_us, irq_us;
    int status;
    int ch;
    int done;

    xil_printf("\r\n=== Iteration 2, stage 3: %d PL ramps -> S2MM, continuous (interrupts) ===\r\n",
               NUM_RAMPS);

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
    if (!cfg->HasS2MM || cfg->RxNumChannels < NUM_RAMPS) {
        xil_printf("ERROR: this is not the mcdma_ramp hardware\r\n");
        return XST_FAILURE;
    }

    /* 2. AXI GPIO: ramps stopped */
    status = XGpio_Initialize(&Gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS) {
        xil_printf("ERROR: XGpio_Initialize failed (%d)\r\n", status);
        return XST_FAILURE;
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));

    /* 3. GIC, then the rings of the four channels (with their interrupts) */
    if (setup_intr(&Mcdma) != XST_SUCCESS) {
        xil_printf("ERROR: interrupt setup failed\r\n");
        return XST_FAILURE;
    }
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (setup_rx(&Mcdma, ch) != XST_SUCCESS) {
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

    do {
        XTime_GetTime(&now);
        done = 1;
        for (ch = 1; ch <= NUM_RAMPS; ch++) {
            if (RxPkts[ch] < RUN_PKTS) {
                done = 0;
            }
        }
    } while (!done && !DmaError && US(now - t0) < RUN_TIMEOUT_US);
    t_end = now;

    /* 5. Overflow counters, then stop the ramps. Wait 1 ms (they finish the
          packet in progress) and turn the interrupts off before printing */
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        ovf[ch] = ramp_overflow(ch);
    }
    XGpio_DiscreteWrite(&Gpio, GPIO_CTRL, CTRL_WORD(0, RAMP_PERIOD));
    do {
        XTime_GetTime(&now);
    } while (US(now - t_end) < 1000U);
    Xil_ExceptionDisable();

    /* 6. Results */
    run_us = US(t_end - t0);
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        drops[ch] = pkt_drops(&Mcdma, ch);      /* read once: reading clears it */
        irq_us = US(IrqTicks[ch]);
        xil_printf("ch%d: %d packets, %d IRQs, %d bad, %d packets missing (TUSER), "
                   "%d samples lost, ramp overflow %d, S2MM dropped %d, handler %d us\r\n",
                   ch, (int)RxPkts[ch], (int)RxIrqs[ch], (int)RxBad[ch], (int)PktJumps[ch],
                   (int)SamplesLost[ch], (int)ovf[ch], (int)drops[ch], (int)irq_us);
    }
    us = (u32)((u64)RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100U);
    xil_printf("%d x %d packets (%d KB) in %d us (ramps alone: %d us): %d MB/s\r\n",
               NUM_RAMPS, RUN_PKTS, NUM_RAMPS * RUN_PKTS * PKT_BYTES / 1024, (int)run_us,
               (int)us, run_us ? (int)((u64)NUM_RAMPS * RUN_PKTS * PKT_BYTES / run_us) : 0);
    irq_us = 0;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        irq_us += US(IrqTicks[ch]);
    }
    xil_printf("CPU in the handlers: %d us = %d.%d %% of the run\r\n", (int)irq_us,
               run_us ? (int)(irq_us * 100U / run_us) : 0,
               run_us ? (int)((irq_us * 1000U / run_us) % 10U) : 0);

    print_regs(&Mcdma);

    status = (done && !DmaError) ? XST_SUCCESS : XST_FAILURE;
    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        if (RxBad[ch] || PktJumps[ch] || SamplesLost[ch] || drops[ch]) {
            status = XST_FAILURE;
        }
    }
    if (!done) {
        xil_printf("TIMEOUT after %d us\r\n", (int)run_us);
    }
    if (DmaError) {
        xil_printf("DMA error interrupt\r\n");
    }
    if (status != XST_SUCCESS) {
        xil_printf("FAIL\r\n");
        return XST_FAILURE;
    }
    xil_printf("PASS: %d ramps streamed %d packets each, nothing lost\r\n", NUM_RAMPS, RUN_PKTS);
    return XST_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* RX (S2MM) channel ch: a ring of RING_BDS descriptors, all of them given */
/* to the DMA, and the channel interrupt                                   */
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
    if (status != XST_SUCCESS) {
        xil_printf("RX ch%d ChanBdCreate failed (%d)\r\n", ch, status);
        return XST_FAILURE;
    }

    for (i = 0; i < RING_BDS; i++) {
        status = XMcDma_ChanSubmit(chan, buf, PKT_BYTES);
        if (status != XST_SUCCESS) {
            xil_printf("RX ch%d ChanSubmit failed (%d)\r\n", ch, status);
            return XST_FAILURE;
        }
        buf += PKT_BYTES;
    }

    /* Handlers, coalescing and IRQ enables. The driver refuses a delay of 0;
       with 0xFF the delay timer runs, but its interrupt (CR bit 6) stays off */
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_DONE, (void *)rx_done, chan);
    XMcdma_ChanSetCallBack(chan, XMCDMA_CHAN_HANDLER_ERROR, (void *)rx_error, chan);
    if (XMcdma_SetChanCoalesceDelay(chan, COALESCE, 0xFF) != XST_SUCCESS) {
        xil_printf("RX ch%d SetChanCoalesceDelay failed\r\n", ch);
        return XST_FAILURE;
    }
    XMcdma_IntrEnable(chan, XMCDMA_IRQ_IOC_MASK | XMCDMA_IRQ_ERROR_MASK);

    status = XMcDma_ChanToHw(chan);
    if (status != XST_SUCCESS) {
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
    if (cfg == NULL) {
        return XST_FAILURE;
    }
    status = XScuGic_CfgInitialize(&Intc, cfg, cfg->CpuBaseAddress);
    if (status != XST_SUCCESS) {
        return XST_FAILURE;
    }

    for (ch = 1; ch <= NUM_RAMPS; ch++) {
        XScuGic_SetPriorityTriggerType(&Intc, RxIrqId[ch], 0xA0, 0x1);
        status = XScuGic_Connect(&Intc, RxIrqId[ch],
                                 (Xil_InterruptHandler)XMcdma_ChanIntrHandler,
                                 XMcdma_GetMcdmaRxChan(dma, ch));
        if (status != XST_SUCCESS) {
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
    for (i = 0; i < n; i++) {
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
            ((sb & XMCDMA_BD_SIDEBAND_STS_TDEST_MASK) >> 16) != (u32)(ch - 1)) {
            RxBad[ch]++;
        }

        /* Whole packets that never arrived: a jump in TUSER */
        if (tuser != NextTuser[ch]) {
            PktJumps[ch] += (u16)(tuser - NextTuser[ch]);
        }
        NextTuser[ch] = tuser + 1;

        /* Only the cache lines of the first and the last word */
        Xil_DCacheInvalidateRange(buf, 32);
        Xil_DCacheInvalidateRange(buf + PKT_BYTES - 32, 32);
        first = w[0];
        last = w[PKT_WORDS - 1];
        if ((first >> 28) != (u32)ch || (last >> 28) != (u32)ch) {
            RxBad[ch]++;
        } else {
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

    if (n > 0) {
        XMcdma_BdChainFree(chan, n, bd_first);

        /* Give the same buffers back, in the same order, and move the tail.
           Not XMcDma_ChanToHw: the driver's interrupt handler has just marked
           the channel idle, and ChanToHw would rewrite CURDESC of a channel
           that is still running. UpdateChanTDesc only moves the tail. */
        for (i = 0; i < n; i++) {
            if (XMcDma_ChanSubmit(chan, bufs[i], PKT_BYTES) != XST_SUCCESS) {
                DmaError = 1;
            }
        }
        if (XMcdma_UpdateChanTDesc(chan) != XST_SUCCESS) {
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

/* Packets the S2MM dropped in channel ch because it had no descriptors.
   Reading this register clears it (the total at 0x14 is not cleared). */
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
    for (ch = 1; ch <= 4; ch++) {
        u32 off = (ch - 1) * XMCDMA_NXTCHAN_OFFSET;

        xil_printf("ch%d: S2MM CR 0x%08x SR 0x%08x, dropped %d\r\n", ch,
                   XMcdma_ReadReg(rx, XMCDMA_CR_OFFSET + off),
                   XMcdma_ReadReg(rx, XMCDMA_SR_OFFSET + off),
                   (int)XMcdma_ReadReg(rx, XMCDMA_PKTDROP_OFFSET + off));
    }
}
```

</details>

Compilado con el toolchain de Vitis contra el BSP de `mcdma_ramp_platform`, sin warnings con
`-Wall -Wextra`, y verificado en la placa. `rx_done` usa 216 B de pila (la pila de IRQ tiene 1 KB).

### Salida en la placa

Con `RAMP_PERIOD` 8:

```
=== Iteration 2, stage 3: 4 PL ramps -> S2MM, continuous (interrupts) ===
4 channels x 32 descriptors of 2048 bytes, 1 interrupt every 8 packets
ramps: period 8 (80 ns per sample, 50 MB/s each, 200 MB/s together), 2000 packets each
ch1: 2000 packets, 250 IRQs, 0 bad, 0 packets missing (TUSER), 0 samples lost, ramp overflow 0, S2MM dropped 0, handler 4213 us
ch2: 2000 packets, 250 IRQs, 0 bad, 0 packets missing (TUSER), 0 samples lost, ramp overflow 0, S2MM dropped 0, handler 4235 us
ch3: 2001 packets, 250 IRQs, 0 bad, 0 packets missing (TUSER), 0 samples lost, ramp overflow 0, S2MM dropped 0, handler 4184 us
ch4: 2000 packets, 250 IRQs, 0 bad, 0 packets missing (TUSER), 0 samples lost, ramp overflow 0, S2MM dropped 0, handler 4310 us
4 x 2000 packets (16000 KB) in 82000 us (ramps alone: 81920 us): 199 MB/s
CPU in the handlers: 16942 us = 20.6 % of the run
S2MM: CCR 0x00010101 CSR 0x00000000 CHEN 0x0000000F ERR 0x00000000, dropped 0
ch1: S2MM CR 0xFF0801A1 SR 0x00060140, dropped 0
ch2: S2MM CR 0xFF0801A1 SR 0x00060140, dropped 0
ch3: S2MM CR 0xFF0801A1 SR 0x00060140, dropped 0
ch4: S2MM CR 0xFF0801A1 SR 0x00060140, dropped 0
PASS: 4 ramps streamed 2000 packets each, nothing lost
```

- **16 MB sin perder nada**: 0 paquetes descartados (por `TUSER` y por el contador del S2MM), 0
  muestras perdidas, `overflow` 0. El PS devolvió los descriptores siempre a tiempo.
- **82 000 µs, y las rampas solas son 81 920 µs**: el tiempo lo ponen las rampas (199 MB/s).
- **250 IRQs por canal** = 2000 / 8. **ch3 recogió 2001**: en su última interrupción ya había
  terminado un paquete más, y `BdChainFromHW` se lo llevó.
- **CPU: 20,6 %** (yo esperaba ~15 %). Son ~17 µs por interrupción, ~2,1 µs por paquete, para
  mover 200 MB/s. El experimento E mide qué parte es coste fijo de cada interrupción.
- **`CR 0xFF0801A1`**: lo previsto (RS, IOC + Err, *coalescing* 8, *delay* 0xFF) más
  `[15:8]` = 1, el umbral de *coalescing* de *packet drop*, que solo existe en S2MM. Ya salía en la
  iteración 1 (`0xFF0401A1`) y se me pasó en la predicción.
- **`SR 0x00060140`**: `[23:16]` = 6, el contador de *coalescing* (faltan 6 para la próxima
  interrupción, así que cada canal completó 2 paquetes más tras su última IRQ, los que las rampas
  terminaron al pararlas). `[15:8]` = 1 es el de *packet drop*. El bit 6 es *delay* (el temporizador
  venció; su interrupción está apagada).
- **`CSR 0x00000000`, sin *Idle***: en las etapas 1 y 2 salía `0x2`, porque los canales se quedaban
  sin descriptores. Aquí el anillo sigue armado y el DMA queda esperando datos.

### Experimento D: ¿cuánto aguanta en continuo?

Baja `RAMP_PERIOD` a 6, 5 y 4. En continuo ya no hay ráfaga que esconda nada: lo que entra tiene que
salir al ritmo del S2MM, que en el experimento C escribía ~336 MB/s con 4 canales.

| `RAMP_PERIOD` | Las 4 rampas | Predicción |
|---|---|---|
| 6 | 267 MB/s | PASS, ~61 ms |
| 5 | 320 MB/s | Al límite: PASS si el S2MM sostiene ~336 MB/s, si no, algunas pérdidas |
| 4 | 400 MB/s | FAIL: el S2MM se queda en ~336 MB/s y se pierde ~16 % de las muestras **dentro** de los paquetes (`ramp overflow` 255, `samples lost` alto), pero **0 paquetes descartados**: siempre hay descriptores |

Con P = 4 el tiempo ya no lo ponen las rampas: 16 MB / 336 MB/s ≈ 49 ms. Las pérdidas por falta de
ancho de banda (`overflow`) y las de descriptores (`dropped`) son cosas distintas, y aquí se ven
separadas.

#### Resultado en la placa

| `RAMP_PERIOD` | Las 4 rampas | Tiempo (rampas solas) | MB/s | Paquetes descartados | Muestras perdidas por canal | CPU en *handlers* |
|---|---|---|---|---|---|---|
| 8 | 200 MB/s | 82 000 µs (81 920) | 199 | 0 | 0 | 20,6 % |
| 6 | 267 MB/s | 61 519 µs (61 440) | 266 | 0 | 0 | 27,7 % |
| 5 | 320 MB/s | 51 280 µs (51 200) | 319 | 0 | 0 | 33,5 % |
| 4 | 400 MB/s | 46 175 µs (40 960) | **354** | **0** | **126 500–127 000** (`overflow` 255) | 36,9 % |

- **P = 6 y P = 5 pasan**, con el tiempo de las rampas más ~80 µs. P = 5 (320 MB/s), que daba por
  "al límite", entra con holgura.
- **P = 4 falla como se predijo, pero el S2MM rinde más**: **354 MB/s sostenidos** (0,885
  palabras/ciclo), no los ~336 del experimento C. Aquel número incluía el arranque; este es el
  ritmo en régimen, y coincide con lo que se vio dentro de un turno en C: ráfagas de 16 palabras
  cada ~18 ciclos.
- **Las cuentas cierran.** Cada rampa produjo 46 175 µs × 25 Mmuestras/s ≈ 1 154 000 muestras:
  1 024 000 recibidas + ~126 600 perdidas. Eso es un **11 %** perdido, justo 1 − 354/400.
- **Pérdidas por ancho de banda, no por descriptores**: 0 paquetes descartados y `TUSER` sin saltos
  en los cuatro canales. Las muestras se pierden dentro de los paquetes (la FIFO de la rampa se
  llena), y los paquetes llegan todos.
- **La CPU cuesta lo mismo en tiempo y más en porcentaje.** Los *handlers* suman ~17 ms en las cuatro
  corridas (8000 paquetes, ~2,1 µs cada uno). Al acortarse la corrida, el porcentaje sube del 20 %
  al 37 %. El coste es por paquete, no por byte: paquetes más grandes o más *coalescing* lo bajan
  (experimento E).

**Conclusión de la iteración 2 en Vitis:** con este hardware, el S2MM escribe en continuo a ~354
MB/s con 4 canales. Con P ≥ 5 (≤ 320 MB/s) las cuatro rampas caben sin perder nada.

### Experimento E: el coste de las interrupciones

Con `RAMP_PERIOD` 8:

1. **`COALESCE` 1**: una interrupción por paquete, 2000 por canal. Compara el porcentaje de CPU con
   el de `COALESCE` 8: cada interrupción tiene un coste fijo (entrar, leer el SR, salir) que el
   *coalescing* reparte entre 8 paquetes.
2. **`RING_BDS` 8 y `COALESCE` 8**: la interrupción llega cuando el anillo ya está **vacío**. Hasta
   que `rx_done` devuelve los descriptores, el canal no tiene dónde poner el paquete siguiente. Si
   la latencia de la interrupción más el *handler* pasan de lo que tarda un paquete (512 × 80 ns ≈
   41 µs), se descartan paquetes. Entonces `packets missing (TUSER)` debe ser igual a
   `S2MM dropped`, y `samples lost` = 512 × descartados, con `ramp overflow` 0.

La regla que sale de aquí: el anillo tiene que tener sitio para los paquetes que llegan mientras
el PS atiende la interrupción, es decir, **`RING_BDS` > `COALESCE`** con margen.

#### Resultado en la placa

| Corrida (P = 8) | IRQs por canal | *Handler* por canal | CPU | Descartados | Resultado |
|---|---|---|---|---|---|
| Etapa 3 (`RING_BDS` 32, `COALESCE` 8) | 250 | ~4,2 ms | 20,6 % | 0 | PASS |
| E1: `COALESCE` 1 | 2001 | ~7,1 ms | **34,7 %** | 0 | PASS |
| E2: `RING_BDS` 8, `COALESCE` 8 | 250 | ~4,2 ms | 20,2 % | **ch2 1, ch4 1** | FAIL |

**E1, el coste de una interrupción.** Con 8 paquetes por IRQ, el *handler* tarda ~16,9 µs; con 1,
~3,6 µs. Si el tiempo es *fijo + n × por paquete*: **~1,9 µs por paquete** y **~1,7 µs fijos por
interrupción**. Esto solo cuenta lo que pasa dentro de `rx_done`. La entrada a la excepción, el
despacho del GIC y la lectura/borrado del SR en `XMcdma_ChanIntrHandler` no se miden, así que el
coste real de cada interrupción es algo mayor. El *coalescing* 8 reparte ese coste fijo y ahorra
~14 puntos de CPU.

**E2, el anillo vacío.** Con `RING_BDS` = `COALESCE`, la interrupción llega con el anillo vacío.
Casi siempre el *handler* devuelve los descriptores antes del siguiente paquete (~41 µs), pero en
2000 vueltas falló **una vez en ch2 y otra en ch4**. Seguramente fue cuando las interrupciones de
varios canales se acumularon y a esos canales les tocó esperar. Lo importante es que las tres
cuentas coinciden:

```
ch2: 2000 packets, 250 IRQs, 0 bad, 1 packets missing (TUSER), 512 samples lost, ramp overflow 0, S2MM dropped 1, ...
ch4: 2000 packets, 250 IRQs, 0 bad, 1 packets missing (TUSER), 512 samples lost, ramp overflow 0, S2MM dropped 1, ...
S2MM: ... dropped 2
```

Hay 1 salto de `TUSER`, el contador del S2MM marca 1, se perdieron 512 muestras (justo un paquete)
y `overflow` es 0: el ancho de banda sobraba y faltó un descriptor. Con `RING_BDS` 32 no pasa:
quedan 24 descriptores libres mientras el PS atiende la interrupción.

**Sorpresa: el contador de descartes de cada canal se borra al leerlo.** En la línea de cada canal
`S2MM dropped` dice 1, y justo después `print_regs` dice 0 para el mismo canal, mientras el total
dice 2. En el HDL del IP (`axi_mcdma_v1_1`), el contador de canal se pone a cero con la señal de
lectura de su registro (`ch_pkt_rst(I) <= axi2ip_rdce(S2MM_CH1_LOW_INDEX + 16*I + 6)`, el registro
0x58 del canal). El total (0x14) solo se borra con el reset. Por eso el código de la etapa 3 (ya
corregido arriba) **lee cada contador una sola vez** y guarda el valor en `drops[]`. La primera
versión lo volvía a leer en la comprobación final y ahí siempre veía 0. En esta corrida no cambió
nada, porque `TUSER` ya marcaba el fallo, pero la comprobación estaba mal.

## Checklist

- [x] `./xsct.sh platform.tcl ramp` y `./xsct.sh app.tcl ramp` crean `mcdma_ramp_platform` y `ramp_app`.
- [x] Etapa 1: 8/8 descriptores, `status 0x8C000000`, `TID 1 TDEST 0`, `TUSER 0..7`, 4096 palabras
      continuas, overflow 0, 4107 µs (rampa sola 4096 µs).
- [x] Experimento B: 90 paquetes descartados en 50 344 µs (98 hechos − 8 con descriptor), overflow 0;
      repetido en la PYNQ-Z1 con el mismo resultado.
- [x] Experimento A (periodo 1): 52 µs, 0 muestras perdidas, stream a 0,996 palabras/ciclo.
- [x] Etapa 2: 4 × 8/8, cada canal con su `TID`/`TDEST`/`TUSER` y datos continuos, `CHEN 0xF`,
      orden `1 3 4 2` estable, 4120 µs, 1 paquete descartado por canal al parar.
- [x] Experimento C: P = 4, 3 → 206 µs sin huecos; P = 2, 1 → huecos en bloques desde 512·k + 3;
      S2MM con 4 canales a ~336 MB/s (r ≈ 0,84); `overflow` también cuenta paquetes descartados.
- [x] Etapa 3: 4 × 2000 paquetes con P = 8, 0 descartados, 0 muestras perdidas, 199 MB/s,
      CPU en los handlers 20,6 % (~2,1 µs por paquete).
- [x] Experimento D: P = 6 y 5 PASS; P = 4 → 354 MB/s sostenidos, 11 % de muestras perdidas dentro
      de los paquetes, 0 paquetes descartados; CPU ~2,1 µs por paquete.
- [x] Experimento E: `COALESCE` 1 → 34,7 % de CPU (~1,7 µs fijos por IRQ + ~1,9 µs por paquete);
      `RING_BDS` = `COALESCE` → 1 descarte en ch2 y ch4 (TUSER = contador = 512 muestras).
      El contador de descartes por canal se borra al leerlo.
