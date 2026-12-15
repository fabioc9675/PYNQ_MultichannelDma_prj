# 7. PYNQ: las rampas en Python, con gráficas

Usamos el **mismo bitstream** de las rampas (`mcdma_ramp`) desde Python, en un notebook de
Jupyter. Capturamos las cuatro rampas con el MCDMA y las **graficamos con matplotlib**.

Se reutiliza casi todo de [04_pynq.md](04_pynq.md): `MMIO` para los registros, `allocate()` para
los buffers y los descriptores, y polling del bit `Cmplt`. Cambian tres cosas:

| Tema | Iteración 1 (loopback) | Rampas |
|---|---|---|
| MCDMA | MM2S + S2MM | **Solo S2MM**: su bloque empieza en `0x500`, y el reset se hace con su CCR (`0x500`) |
| Origen de los datos | El PS escribe los buffers TX | Las rampas del PL, que se controlan con el **AXI GPIO** |
| Cómo se revisa | RX = TX | Muestras **consecutivas**: `valor − índice` debe ser constante |

**Por qué aquí no hay streaming continuo.** En PYNQ no hay interrupciones (ver
[4.4](04_pynq.md#44-por-qué-aquí-no-hay-interrupciones)). Además, cada `invalidate()` con lectura
cuesta ~250 µs, y un paquete a periodo 8 dura 41 µs. Python no puede devolver descriptores a ese
ritmo. Por eso se hacen **capturas**: N descriptores por canal, una corrida y se para. Es lo que
hace un osciloscopio con un disparo: captura un bloque y lo muestra.

## 7.0 Preparar los archivos

En **Git Bash**, desde la raíz del repo:

```bash
./PYNQ/get_overlay.sh ramp
```

Deja `Products/pynq/mcdma_ramp.bit` y `mcdma_ramp.hwh`, con el mismo nombre base, como pide PYNQ.
Ya están versionados para el build `mcdma_ramp-v0.0.0-962B830`, así que solo hace falta repetirlo
si cambias el XSA.

Cópialos a la placa, a la misma carpeta de la iteración 1:

```bash
scp Products/pynq/mcdma_ramp.bit Products/pynq/mcdma_ramp.hwh xilinx@pynq:~/jupyter_notebooks/mcdma/
```

En Jupyter (`http://pynq:9090`), entra a `mcdma` y crea un notebook nuevo de Python 3:
**`mcdma_ramp.ipynb`**. Cada bloque de código es una celda. Para versionarlo, descárgalo
(*File → Download*) a `PYNQ/mcdma_ramp.ipynb`, junto al de la iteración 1.

> **Sobre las salidas esperadas.** Las celdas se probaron en el PC contra un **modelo simulado**
> del MCDMA, del GPIO y de las rampas. El modelo comprueba la lógica: direcciones, descriptores,
> revisión de los datos, gráficas y liberación de memoria. Los tiempos y los valores de los
> registros son **predicciones** a partir de las etapas de Vitis.

## 7.1 Etapa 1 — Overlay, registros y GPIO

### Celda 1 — Cargar el overlay

```python
import time
import numpy as np
import matplotlib.pyplot as plt
from matplotlib.ticker import MaxNLocator
import pynq
from pynq import Overlay, MMIO, allocate

print("PYNQ", pynq.__version__)

ol = Overlay("mcdma_ramp.bit")

for name, ip in ol.ip_dict.items():
    if "phys_addr" in ip:          # the PS (processing_system7_0) has no address
        print(f"{name:22s} 0x{ip['phys_addr']:08X}  {ip['type']}")
    else:
        print(f"{name:22s} (no address)  {ip['type']}")
```

Deben aparecer `axi_mcdma_0` en **`0x43C00000`** y `axi_gpio_0` en **`0x41200000`**, las mismas
direcciones que en Vitis. Los IP de stream (rampas, FIFO, switch) no tienen registros y pueden no
salir.

### Celda 2 — Registros del MCDMA y control de las rampas

- **`ramps(mask, period)`** escribe la palabra `ctrl` de las rampas: enables en `[3:0]` y periodo
  en `[31:16]`. Es la `CTRL_WORD` de Vitis.
- **`overflow(ch)`** lee el canal 2 del GPIO, 8 bits por rampa.
- El contador de paquetes descartados de cada canal (`PKTDROP`, `0x58`) **se borra al leerlo**
  (lo vimos en el experimento E de Vitis). Por eso `show_regs` solo muestra el total (`0x14`), y
  `capture` lee cada contador una sola vez.

```python
def mmio(name):
    ip = ol.ip_dict[name]
    return MMIO(ip["phys_addr"], ip["addr_range"])

mcdma = mmio("axi_mcdma_0")
gpio = mmio("axi_gpio_0")

# MCDMA with S2MM only: its block starts at 0x500
S2MM = 0x500
CCR, CSR, CHEN, ERR = 0x00, 0x04, 0x08, 0x10
CPKTDROP = 0x14                # packets dropped, all channels (not cleared on read)
# Per-channel registers: channel n at +0x40 + (n-1)*0x40
CR, SR, CURDESC, TAILDESC = 0x40, 0x44, 0x48, 0x50
PKTDROP = 0x58                 # packets dropped by this channel: CLEARED ON READ

CCR_RS    = 1 << 0
CCR_RESET = 1 << 2
CR_FETCH  = 1 << 0

# AXI GPIO: channel 1 (output) = ctrl of the 4 ramps, channel 2 (input) = overflows
GPIO_DATA, GPIO2_DATA = 0x00, 0x08
NUM_RAMPS = 4
PKT_WORDS = 512                # generic PKT_WORDS of axis_ramp


def chan_reg(ch, off):
    """Address of an S2MM per-channel register (ch = 1..4)."""
    return S2MM + off + (ch - 1) * 0x40


def ramps(mask, period):
    """ctrl: [3:0] enables (bit ch-1), [31:16] period in 10 ns cycles."""
    gpio.write(GPIO_DATA, ((period & 0xFFFF) << 16) | (mask & 0xF))


def overflow(ch):
    """Samples ramp ch could not output (saturates at 255; cleared when it starts)."""
    return (gpio.read(GPIO2_DATA) >> 8 * (ch - 1)) & 0xFF


def reset_mcdma():
    mcdma.write(S2MM + CCR, CCR_RESET)
    for _ in range(1000):
        if not mcdma.read(S2MM + CCR) & CCR_RESET:
            return
    raise RuntimeError("MCDMA reset did not finish")


def decode_csr(value):
    flags = [n for b, n in ((0, "Halted"), (1, "Idle")) if value & (1 << b)]
    return f"0x{value:08X} " + " ".join(flags)


def show_regs(chans=(1, 2, 3, 4)):
    print(f"S2MM: CCR 0x{mcdma.read(S2MM + CCR):08X}  CSR {decode_csr(mcdma.read(S2MM + CSR))}  "
          f"CHEN 0x{mcdma.read(S2MM + CHEN):08X}  ERR 0x{mcdma.read(S2MM + ERR):08X}  "
          f"dropped (total) {mcdma.read(S2MM + CPKTDROP)}")
    for ch in chans:
        print(f"ch{ch}: CR 0x{mcdma.read(chan_reg(ch, CR)):08X}  "
              f"SR 0x{mcdma.read(chan_reg(ch, SR)):08X}  ramp overflow {overflow(ch)}")


ramps(0, 100)                  # ramps stopped
reset_mcdma()
print(f"GPIO ctrl 0x{gpio.read(GPIO_DATA):08X}")
show_regs()
```

Salida en la placa, idéntica a la predicha:

```
GPIO ctrl 0x00640000
S2MM: CCR 0x00010100  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010100  SR 0x00010101  ramp overflow 0
ch2: CR 0x00010100  SR 0x00010101  ramp overflow 0
ch3: CR 0x00010100  SR 0x00010101  ramp overflow 0
ch4: CR 0x00010100  SR 0x00010101  ramp overflow 0
```

- `0x00640000`: rampas paradas, con periodo 100 (`0x64`).
- Son los valores de reset del S2MM de la iteración 1 ([4.1](04_pynq.md#41-etapa-1--cargar-el-overlay-y-ver-los-registros)),
  con `CHEN = 0x1` de fábrica. Si alguno cambia, el MCDMA de este diseño tiene otro valor de reset.

## 7.2 Etapa 2 — Una rampa, capturada y graficada

### Celda 3 — Descriptores y captura

`capture(chans, num_pkts, period)` hace la etapa 1 de Vitis:

1. Para las rampas y hace reset del MCDMA.
2. Por canal, reserva `num_pkts` buffers de 2 KB (uno por paquete), rellenos con `0xDEADBEEF`, y
   arma una cadena con **un descriptor por paquete**. `TAILDESC` es el último descriptor: el canal
   se detiene ahí.
3. Arranca todas las rampas **con una sola escritura del GPIO**, así que empiezan juntas en la
   muestra 0.
4. Hace polling del `Cmplt` del último descriptor de cada canal y luego para las rampas. Cada una
   termina su paquete en curso; ese paquete ya no tiene descriptor, así que el S2MM lo descarta y
   lo cuenta en `dropped after the last BD`.
5. Revisa cada canal:
   - el status (`Cmplt`, SOF + EOF, 2048 bytes, sin error);
   - el sideband (`TID` = canal, `TDEST` = canal − 1, `TUSER` = 0, 1, 2…);
   - el canal en `[31:28]` de cada palabra;
   - que la primera muestra sea 0;
   - las **muestras perdidas**: `última − primera − (palabras − 1)`.
6. Devuelve las muestras de cada canal (`[27:0]`) como un arreglo `numpy` **copiado**, y libera la
   memoria CMA.

```python
BD_WORDS = 16                  # 0x40 bytes per descriptor (required alignment)
NXTDESC        = 0x00 // 4
BUFFER_ADDRESS = 0x08 // 4
CONTROL        = 0x14 // 4
RX_STATUS      = 0x18 // 4
RX_SIDEBAND    = 0x1C // 4     # TID [31:24], TDEST [19:16], TUSER [15:0]

STS_CMPLT = 1 << 31
STS_ERR   = 7 << 28
STS_SOF_EOF = 3 << 26          # RXSOF + RXEOF: the packet fits in one descriptor
LEN_MASK  = (1 << 23) - 1
SAMPLE_MASK = (1 << 28) - 1    # TDATA = channel [31:28] & sample [27:0]


def bd_addr(bds, i):
    return bds.physical_address + i * BD_WORDS * 4


def build_rx_chain(bufs):
    """One descriptor per packet (one row of bufs)."""
    n, words = bufs.shape
    bds = allocate(shape=(n, BD_WORDS), dtype=np.uint32)
    bds[:] = 0
    for i in range(n):
        bds[i, NXTDESC] = bd_addr(bds, (i + 1) % n)
        bds[i, BUFFER_ADDRESS] = bufs.physical_address + i * words * 4
        bds[i, CONTROL] = words * 4            # buffer size
    bds.flush()
    return bds


def start_chan(ch, bds):
    """Same order as XMcDma_ChanToHw. TAILDESC = last BD: the channel stops there."""
    mcdma.write(chan_reg(ch, CURDESC), bd_addr(bds, 0))
    mcdma.write(S2MM + CCR, mcdma.read(S2MM + CCR) | CCR_RS)
    mcdma.write(chan_reg(ch, CR), mcdma.read(chan_reg(ch, CR)) | CR_FETCH)
    mcdma.write(chan_reg(ch, TAILDESC), bd_addr(bds, len(bds) - 1))
    mcdma.write(S2MM + CHEN, mcdma.read(S2MM + CHEN) | (1 << (ch - 1)))


def capture(chans, num_pkts, period, verbose=False, timeout=2.0):
    """Arm num_pkts descriptors per channel, start the ramps, poll, stop.
    Returns {ch: samples (num_pkts*512 values)} with the copies already checked."""
    ramps(0, period)
    reset_mcdma()
    bufs, bds = {}, {}
    for ch in chans:
        bufs[ch] = allocate(shape=(num_pkts, PKT_WORDS), dtype=np.uint32)
        bufs[ch][:] = 0xDEADBEEF
        bufs[ch].flush()
        bds[ch] = build_rx_chain(bufs[ch])
        start_chan(ch, bds[ch])

    mask = sum(1 << (ch - 1) for ch in chans)
    t0 = time.perf_counter()
    ramps(mask, period)                        # all ramps start at sample 0 together
    finished = {}
    while len(finished) < len(chans) and time.perf_counter() - t0 < timeout:
        for ch in chans:
            if ch not in finished:
                bds[ch].invalidate()
                if bds[ch][-1, RX_STATUS] & STS_CMPLT:
                    finished[ch] = time.perf_counter() - t0
    ramps(0, period)                           # each ramp ends its packet and stops
    time.sleep(0.001)

    ramp_us = num_pkts * PKT_WORDS * period / 100
    print(f"{len(chans)} ramp(s), period {period} ({period * 10} ns per sample), "
          f"{num_pkts} packets of {PKT_WORDS * 4} bytes each: ramps alone {ramp_us:.0f} us")
    samples, failed = {}, 0
    for ch in chans:
        bds[ch].invalidate()
        bufs[ch].invalidate()
        sts = bds[ch][:, RX_STATUS]
        sb = bds[ch][:, RX_SIDEBAND]
        data = np.array(bufs[ch]).ravel()      # copy: the CMA buffer is freed below
        done = int(np.count_nonzero(sts & STS_CMPLT))
        bad = int(np.count_nonzero(((sts & STS_ERR) != 0)
                                   | ((sts & STS_SOF_EOF) != STS_SOF_EOF)
                                   | ((sts & LEN_MASK) != PKT_WORDS * 4)
                                   | ((sb >> 24) != ch)
                                   | (((sb >> 16) & 0xF) != ch - 1)))
        tuser_jumps = int(np.count_nonzero((sb & 0xFFFF) != np.arange(num_pkts)))
        wrong_ch = int(np.count_nonzero((data >> 28) != ch))
        s = (data & SAMPLE_MASK).astype(np.int64)
        lost = int(s[-1] - s[0] - (len(s) - 1))  # samples that never arrived
        dropped = mcdma.read(chan_reg(ch, PKTDROP))   # read once: it clears
        t_us = f"{finished[ch] * 1e6:6.0f} us" if ch in finished else "TIMEOUT"
        print(f"ch{ch}: {done}/{num_pkts} packets in {t_us}, bad {bad}, TUSER wrong {tuser_jumps}, "
              f"wrong channel {wrong_ch}, first sample {s[0]}, samples lost {lost}, "
              f"ramp overflow {overflow(ch)}, dropped after the last BD {dropped}")
        if verbose:
            for i in range(num_pkts):
                st, b = int(sts[i]), int(sb[i])
                print(f"  BD {i}: STATUS 0x{st:08X} {st & LEN_MASK} bytes | TID {b >> 24} "
                      f"TDEST {b >> 16 & 0xF} TUSER {b & 0xFFFF} | "
                      f"0x{int(bufs[ch][i, 0]):08X} .. 0x{int(bufs[ch][i, -1]):08X}")
        if (ch not in finished or done != num_pkts or bad or tuser_jumps or wrong_ch
                or s[0] != 0 or lost):
            failed += 1
        samples[ch] = s
    show_regs(chans)
    for buf in list(bufs.values()) + list(bds.values()):
        buf.freebuffer()
    print("PASS" if failed == 0 else f"FAIL: {failed} channel(s)")
    return samples
```

### Celda 4 — Correr la etapa 2

```python
# Stage 2: ramp 1 only, 8 packets, period 100 (like Vitis stage 1)
r = capture((1,), 8, 100, verbose=True)
```

Salida en la placa:

```
1 ramp(s), period 100 (1000 ns per sample), 8 packets of 2048 bytes each: ramps alone 4096 us
ch1: 8/8 packets in  22445 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 0, ramp overflow 0, dropped after the last BD 36
  BD 0: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 0 | 0x10000000 .. 0x100001FF
  BD 1: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 1 | 0x10000200 .. 0x100003FF
  ...
  BD 7: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 7 | 0x10000E00 .. 0x10000FFF
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000  dropped (total) 36
ch1: CR 0x00010101  SR 0x00010131  ramp overflow 0
PASS
```

- **Los datos, perfectos**: `STATUS 0x8C000800` = `Cmplt` + `RXSOF` + `RXEOF` + `0x800` (2048
  bytes); `TID 1 TDEST 0 TUSER 0..7`; canal 1 en `[31:28]` y muestras 0..4095 continuas entre
  paquetes (`0x100001FF` → `0x10000200`). En Vitis el status salía `0x8C000000` porque el programa
  quitaba los bytes.
- **`SR 0x00010131`, `CSR Idle`**: los mismos que la etapa 1 de Vitis (bit 4 = *packet drop*).
- **22 445 µs en vez de ~4400, y 36 paquetes descartados en vez de 1**: las dos cosas cuadran.
  (8 + 36) paquetes × 512 µs = 22,5 ms, así que **la rampa corrió 22,5 ms**. Ese es el tiempo que
  Python tardó en *ver* el último `Cmplt` y parar las rampas. El DMA terminó los 8 paquetes a los
  ~4,1 ms, y todo lo que la rampa produjo después se descartó, sin descriptor.
- **Era la primera ejecución.** Al repetir la celda (In [22] del notebook guardado):
  `8/8 packets in 5331 us` y `dropped after the last BD 3`. La cuenta cuadra igual:
  ~5,6 ms de rampa / 512 µs = 11 paquetes, 8 con descriptor y 3 descartados. Los ~1,2 ms sobre
  los 4096 µs de la rampa son el polling de Python: cada vuelta hace un `invalidate()` y una lectura
  del descriptor, y solo para las rampas cuando ve el `Cmplt`.

### Celda 5 — La gráfica

`plot_ramps()` dibuja dos cosas en función de la palabra recibida:

- **Arriba, el valor de cada muestra.** Si no se pierde nada, es una recta de pendiente 1.
- **Abajo, `valor − índice`**: las muestras perdidas acumuladas. Sin pérdidas, una línea plana en
  0; cada hueco en los datos es un **escalón**.

Las líneas grises verticales marcan dónde empieza cada paquete de 512 palabras.

```python
def plot_ramps(samples, period, first=0, count=None):
    """Words first .. first+count-1 of each channel.
    Top: sample value against word received (a line of slope 1 if nothing is lost).
    Bottom: samples lost so far (value - word index)."""
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(10, 6), sharex=True)
    for ch, s in samples.items():
        end = len(s) if count is None else first + count
        idx = np.arange(first, end)
        ax1.plot(idx, s[first:end], label=f"ch{ch}", lw=1)
        ax2.plot(idx, s[first:end] - idx, label=f"ch{ch}", lw=1)
    for k in range((first // PKT_WORDS + 1) * PKT_WORDS, idx[-1] + 1, PKT_WORDS):
        ax1.axvline(k, color="0.85", lw=0.5, zorder=0)    # packet boundaries
        ax2.axvline(k, color="0.85", lw=0.5, zorder=0)
    ax1.set_ylabel("sample value")
    ax1.set_title(f"PL ramps through the MCDMA, period {period} "
                  f"({100 / period:.0f} Msamples/s per ramp)")
    ax1.legend(loc="upper left")
    ax2.set_ylabel("samples lost so far")
    ax2.yaxis.set_major_locator(MaxNLocator(integer=True))
    ax2.set_xlabel("word received (grey lines: packet boundaries)")
    plt.tight_layout()
    plt.show()


plot_ramps(r, 100)
```

En la placa sale lo esperado: una recta de 0 a 4095 arriba y una línea plana en 0 abajo, con 7
líneas grises.

## 7.3 Etapa 3 — Las cuatro rampas

### Celda 6 — Cuatro rampas a periodo 8

64 paquetes por canal: 128 KB por canal, 2,6 ms de rampa. Son 200 MB/s en total, que caben de
sobra (en Vitis, el S2MM sostenía 354 MB/s).

```python
# Stage 3: the 4 ramps, 64 packets each (128 KB per channel), period 8
r = capture((1, 2, 3, 4), 64, 8)
plot_ramps(r, 8)
```

Salida en la placa:

```
4 ramp(s), period 8 (80 ns per sample), 64 packets of 2048 bytes each: ramps alone 2621 us
ch1: 64/64 packets in   3601 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 0, ramp overflow 0, dropped after the last BD 25
ch2: 64/64 packets in   2820 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 0, ramp overflow 0, dropped after the last BD 25
ch3: 64/64 packets in   3078 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 0, ramp overflow 0, dropped after the last BD 25
ch4: 64/64 packets in   3333 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 0, ramp overflow 0, dropped after the last BD 25
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 100
ch1: CR 0x00010101  SR 0x00010131  ramp overflow 0
ch2: CR 0x00010101  SR 0x00010131  ramp overflow 0
ch3: CR 0x00010101  SR 0x00010131  ramp overflow 0
ch4: CR 0x00010101  SR 0x00010131  ramp overflow 0
PASS
```

En la gráfica, **las cuatro rectas quedan una encima de otra** (las rampas arrancan juntas y no
pierden nada), y abajo las cuatro líneas están planas en 0.

- **Los tiempos son del polling, no del DMA.** Van de ~257 en ~257 µs: 2820 (ch2), 3078 (ch3),
  3333 (ch4) y 3601 (ch1). Cada `invalidate()` + lectura cuesta eso, y el bucle revisa los
  canales en orden: ch1 se revisó justo antes de terminar (~2,6 ms) y le volvió a tocar una vuelta
  entera después (4 × 257 µs).
- **25 descartados por canal** (yo predije 1): las rampas corren hasta que Python ve el último
  canal. 3601 µs / 40,96 µs por paquete ≈ 89 paquetes, 64 con descriptor → 25. Como en la celda 4,
  el contador es un reloj de cuánto tardó Python en parar.

### Celda 7 — Más de lo que cabe: periodo 4

Cuatro rampas a periodo 4 son 400 MB/s, más que los ~354 MB/s que escribe el S2MM (experimento D de
Vitis). Las FIFO absorben los primeros ~4 paquetes de cada rampa; a partir de ahí, la rampa
pierde muestras **dentro** de los paquetes.

```python
# Period 4: 4 x 100 MB/s = 400 MB/s, more than the S2MM writes (~354 MB/s)
r = capture((1, 2, 3, 4), 64, 4)
plot_ramps(r, 4)
plot_ramps(r, 4, first=20 * PKT_WORDS, count=200)   # 200 words of packet 20
```

Salida en la placa:

```
4 ramp(s), period 4 (40 ns per sample), 64 packets of 2048 bytes each: ramps alone 1311 us
ch1: 64/64 packets in   2597 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 2141, ramp overflow 255, dropped after the last BD 114
ch2: 64/64 packets in   2960 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 2285, ramp overflow 255, dropped after the last BD 114
ch3: 64/64 packets in   3398 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 2429, ramp overflow 255, dropped after the last BD 114
ch4: 64/64 packets in   3726 us, bad 0, TUSER wrong 0, wrong channel 0, first sample 0, samples lost 2573, ramp overflow 255, dropped after the last BD 114
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 456
ch1: CR 0x00010101  SR 0x00010131  ramp overflow 255
...
FAIL: 4 channel(s)
```

- **`FAIL` por falta de ancho de banda, no de descriptores:** `bad 0`, `TUSER wrong 0`,
  `ramp overflow 255` en las cuatro, y entre 2141 y 2573 muestras perdidas por canal (predicción:
  2000–4000).
- **Las pérdidas crecen 144 por canal (2141, 2285, 2429, 2573), exacto.** 144 muestras a
  25 Msamples/s son 5,76 µs, lo que tarda el S2MM en escribir un paquete de 2 KB a ~354 MB/s
  (5,8 µs). El último paquete de cada canal llega un turno del switch después que el del canal
  anterior, y mientras tanto su rampa siguió produciendo: un paquete de retraso = 144 muestras más
  entre la primera y la última.
- **Primera gráfica:** abajo, cuatro líneas en 0 hasta la palabra ~11 500–14 000 (paquete
  ~23–27), y desde ahí una **escalera** casi recta, un escalón por paquete. Pendiente de ch1:
  2141 perdidas de ~20 900 producidas = 10,2 %, es decir, el S2MM escribió ~359 MB/s de los 400
  (exp. D de Vitis: 354).
- **Por qué tardan tanto en empezar las pérdidas** (yo había escrito "los primeros ~4 paquetes", y
  estaba mal): cada FIFO guarda 2048 palabras, pero se llena solo con el **déficit**, una fracción
  pequeña de lo que produce la rampa. Con el S2MM a ~336 MB/s al arrancar (exp. C), el déficit es
  ~16 %, y 2048 / 0,16 ≈ 12 800 palabras: justo donde empieza la escalera.
- **Segunda gráfica (paquete 20): plana.** Por lo anterior, el paquete 20 todavía no pierde nada.
  Para ver un escalón, haz el zoom en un paquete de la zona que pierde. Cada escalón es un bloque
  de ~58 muestras perdidas por paquete (2141 / 37), al principio del paquete (exp. C: desde
  `512·k + 3`):

```python
plot_ramps(r, 4, first=50 * PKT_WORDS - 20, count=100)   # around the start of packet 50
```

En la placa (repitiendo la celda 7 con este zoom): **un escalón en cada canal justo al empezar el
paquete 50**, en la palabra 25 602–25 603 (`512·50 + 2..3`), de **~60 muestras** (ch1 de ~1255 a
~1315). Arriba, la recta da el mismo salto. Antes y después del escalón no se pierde nada: las
pérdidas no van repartidas por el paquete, sino **en bloque, al principio de cada paquete**. Es
el momento en que la FIFO está llena esperando su turno en el switch.

La repetición también muestra que el resultado es estable: pérdidas 2142/2286/2430/2574 (una más
que la primera vez en cada canal, la misma diferencia de 144). Los descartados cambiaron (67 en
vez de 114) porque dependen de cuándo el polling ve el final.

Prueba también con periodo 2 o 1: la escalera empieza antes y se hace más empinada.

## Checklist

- [x] Celda 2: registros tras el reset y `ramp overflow 0` (idénticos a lo predicho).
- [x] Etapa 2: 8/8 paquetes, `TUSER` 0..7, primera muestra 0, 0 perdidas; recta y línea plana.
      El polling tardó 22,4 ms en ver el final (36 paquetes descartados): repetir para ver si es
      solo la primera ejecución.
- [x] Etapa 2 repetida: 5331 µs y 3 descartados; los 22 ms eran solo de la primera ejecución.
- [x] Etapa 3, periodo 8: 4 × 64/64, 0 perdidas, las cuatro rectas superpuestas (25 descartados por canal: polling).
- [x] Periodo 4: 2141..2573 perdidas (+144 por canal), descriptores perfectos, escalera desde el paquete ~23.
- [x] Zoom en el paquete 50: un escalón de ~60 muestras en la palabra `512·50 + 3`, en los cuatro canales.
