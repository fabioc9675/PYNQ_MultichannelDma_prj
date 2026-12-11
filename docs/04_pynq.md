# 4. PYNQ: el mismo MCDMA desde Python

En esta parte controlamos **el mismo bitstream** desde Linux, con Python en un notebook de
Jupyter. No hace falta cambiar nada en Vivado.

La idea es la misma que en el proyecto SG: armamos los descriptores **a mano**, escribimos los
registros del MCDMA y leemos lo que el DMA escribió de vuelta. Aquí hay además una razón
práctica: **PYNQ no trae driver para el MCDMA**. Su clase `DMA` es solo para el AXI DMA en modo
simple.

## Qué cambia respecto a bare-metal

| Tema | Vitis bare-metal | PYNQ (Linux) |
|---|---|---|
| Memoria | Direcciones fijas (`0x10000000`, `0x11000000`…) | **`allocate()`**: memoria física (CMA) y su `physical_address` |
| Caché | `Xil_DCacheFlushRange` / `Xil_DCacheInvalidateRange` | `buf.flush()` / `buf.invalidate()` |
| Registros | Driver `xmcdma` | **`MMIO`** con la dirección de `ol.ip_dict` |
| Descriptores | `XMcDma_ChanBdCreate`, `ChanSubmit`… | Arreglo `numpy` de 16 palabras por descriptor |
| Fin de la transferencia | Interrupciones por canal (etapa 3) | **Polling** del bit `Cmplt` (ver [4.4](#44-por-qué-aquí-no-hay-interrupciones)) |

Lo que ya sabemos de las etapas de Vitis y se escribe ahora a mano:

- **Descriptor del MCDMA ≠ descriptor del AXI DMA.**
  - `CONTROL` está en `0x14` (no en `0x18`) y lleva **SOF/EOF en los bits 31/30** (no 27/26).
  - En **TX**, `0x18` es el sideband que enviamos (`TID`, `TUSER`) y `0x1C` el STATUS.
  - En **RX** es al revés: `0x18` es el STATUS y `0x1C` el sideband recibido, con `TDEST`.
- **Arranque de un canal**, en el mismo orden que `XMcDma_ChanToHw`:
  1. CURDESC
  2. `RS` en el CCR común
  3. `Fetch` en el CR del canal
  4. TAILDESC
  5. su bit en `CHEN`
- **El STATUS no viene enmascarado**: bits de estado arriba y bytes transferidos abajo
  (`[22:0]`).
- **`TDEST` = canal − 1** en RX.

> **No uses `ol.axi_mcdma_0`.** Al escribir ese nombre PYNQ intenta asignarle un driver. Aquí
> vamos directo a los registros con `MMIO`, usando la dirección que aparece en `ol.ip_dict`.

## 4.0 Preparar los archivos

### Extraer el bitstream y el `.hwh`

PYNQ necesita dos archivos con el **mismo nombre base**: el bitstream (`.bit`) y la descripción
del hardware (`.hwh`, de donde PYNQ saca las direcciones de los IP). Los dos están dentro del XSA
(`mcdma-v0.0.1`).

En **Git Bash**, desde la raíz del repo:

```bash
./PYNQ/get_overlay.sh
```

Deja `Products/pynq/mcdma.bit` y `Products/pynq/mcdma.hwh`.

### Copiarlos a la placa

La PYNQ-Z2 tiene que estar encendida con la imagen de PYNQ y en red. Si el nombre `pynq` no
resuelve, usa la IP de la placa (con cable directo suele ser `192.168.2.99`). El usuario es
`xilinx`; la contraseña la escribes tú.

En **Git Bash**, desde la raíz del repo:

```bash
ssh xilinx@pynq "mkdir -p ~/jupyter_notebooks/mcdma"
```

```bash
scp Products/pynq/mcdma.bit Products/pynq/mcdma.hwh xilinx@pynq:~/jupyter_notebooks/mcdma/
```

> Alternativa sin consola: en el Explorador de Windows abre `\\pynq\xilinx` (Samba) y copia
> los dos archivos a `jupyter_notebooks\mcdma\`.

### Crear el notebook

1. Abre `http://pynq:9090` en el navegador (o la IP de la placa) y entra a Jupyter.
2. Entra a la carpeta `mcdma` y crea un notebook nuevo de **Python 3**. Llámalo `mcdma.ipynb`.
3. Cada bloque de código de esta guía es **una celda**. Escríbela y ejecútala con `Shift+Enter`.

Para versionar el notebook, descárgalo desde Jupyter (*File → Download*) y guárdalo en
`PYNQ/mcdma.ipynb` del repo.

> **Sobre las salidas esperadas.** Las celdas se probaron contra un **modelo simulado** del
> MCDMA en el PC, no contra la placa. El modelo comprueba la lógica: descriptores, orden de
> arranque, enrutado por `TDEST`, comprobaciones y liberación de memoria. Los **tiempos** y los
> valores de algunos registros tras el reset son **predicciones** que la placa confirmará.

## 4.1 Etapa 1 — Cargar el overlay y ver los registros

### Celda 1 — Cargar el overlay

`Overlay` programa la FPGA con el `.bit` y lee el `.hwh` que está al lado.

```python
import time
import numpy as np
import pynq
from pynq import Overlay, MMIO, allocate

print("PYNQ", pynq.__version__)

ol = Overlay("mcdma.bit")

for name, ip in ol.ip_dict.items():
    if "phys_addr" in ip:          # the PS (processing_system7_0) has no address
        print(f"{name:22s} 0x{ip['phys_addr']:08X}  {ip['type']}")
    else:
        print(f"{name:22s} (no address)  {ip['type']}")
```

Deberías ver `axi_mcdma_0` en **`0x43C00000`**, la misma dirección que en Vitis, de tipo
`xilinx.com:ip:axi_mcdma:1.1`. El PS (`processing_system7_0`) aparece sin dirección. La FIFO no
tiene registros, así que puede no aparecer.

### Celda 2 — Registros del MCDMA

Las constantes son las del mapa de registros de [00_teoria_mcdma.md](00_teoria_mcdma.md):
- un bloque común por dirección: MM2S en `0x000`, S2MM en `0x500`;
- un bloque de `0x40` por canal, a partir de `+0x40`.

`chan_reg()` calcula la dirección de un registro de canal.

```python
mcdma_ip = ol.ip_dict["axi_mcdma_0"]
mcdma = MMIO(mcdma_ip["phys_addr"], mcdma_ip["addr_range"])

# Register blocks: MM2S (TX) at 0x000, S2MM (RX) at 0x500
MM2S, S2MM = 0x000, 0x500
# Common registers (offset inside the block)
CCR, CSR, CHEN, ERR = 0x00, 0x04, 0x08, 0x10
TX_WRR = 0x18                  # MM2S only: WRR weights, 4 bits per channel
# Per-channel registers: channel n at +0x40 + (n-1)*0x40
CR, SR, CURDESC, TAILDESC = 0x40, 0x44, 0x48, 0x50

CCR_RS    = 1 << 0             # Run/Stop (common to all channels)
CCR_RESET = 1 << 2             # Soft reset (resets MM2S and S2MM)
CR_FETCH  = 1 << 0             # the channel may fetch descriptors


def chan_reg(side, ch, off):
    """Address of a per-channel register (ch = 1..4)."""
    return side + off + (ch - 1) * 0x40


def reset_mcdma():
    mcdma.write(MM2S + CCR, CCR_RESET)
    for _ in range(1000):
        if not mcdma.read(MM2S + CCR) & CCR_RESET:
            return
    raise RuntimeError("MCDMA reset did not finish")


def decode_csr(value):
    flags = [n for b, n in ((0, "Halted"), (1, "Idle")) if value & (1 << b)]
    return f"0x{value:08X} " + " ".join(flags)


def show_regs(chans=(1, 2, 3, 4)):
    for name, side in (("MM2S", MM2S), ("S2MM", S2MM)):
        print(f"{name}: CCR 0x{mcdma.read(side + CCR):08X}  "
              f"CSR {decode_csr(mcdma.read(side + CSR))}  "
              f"CHEN 0x{mcdma.read(side + CHEN):08X}  ERR 0x{mcdma.read(side + ERR):08X}")
    print(f"TX_WRR 0x{mcdma.read(MM2S + TX_WRR):08X}")
    for ch in chans:
        print(f"ch{ch}: MM2S CR 0x{mcdma.read(chan_reg(MM2S, ch, CR)):08X} "
              f"SR 0x{mcdma.read(chan_reg(MM2S, ch, SR)):08X} | "
              f"S2MM CR 0x{mcdma.read(chan_reg(S2MM, ch, CR)):08X} "
              f"SR 0x{mcdma.read(chan_reg(S2MM, ch, SR)):08X}")


reset_mcdma()
show_regs()
```

Salida obtenida en la PYNQ-Z2:

```
MM2S: CCR 0x00010000  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000
S2MM: CCR 0x00010100  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000
TX_WRR 0x11111111
ch1: MM2S CR 0x00010000 SR 0x00010001 | S2MM CR 0x00010100 SR 0x00010101
ch2: MM2S CR 0x00010000 SR 0x00010001 | S2MM CR 0x00010100 SR 0x00010101
ch3: MM2S CR 0x00010000 SR 0x00010001 | S2MM CR 0x00010100 SR 0x00010101
ch4: MM2S CR 0x00010000 SR 0x00010001 | S2MM CR 0x00010100 SR 0x00010101
```

- **`Halted`** en los dos CSR: tras el reset `RS = 0` (bit 0 del CCR).
- **El CCR no es `0`**: `0x0001_0000` en MM2S y `0x0001_0100` en S2MM son sus valores de reset.
  Son los mismos que en Vitis (`0x00010001` / `0x00010101`) menos el bit `RS`. Por eso no
  cambiaron en la etapa 3 de Vitis: nunca fueron una copia del CR.
- **`CHEN` = `0x1` tras el reset** (yo predije 0): el canal 1 sale habilitado de fábrica. No
  estorba, porque `start_chan()` solo pone bits a 1 y nunca arranca un canal sin escribir antes
  su CURDESC y su TAILDESC. Pero es la razón de que la etapa 1 de Vitis mostrara `CHEN 0x1`
  aunque solo habilitáramos ese canal.
- **`TX_WRR` = `0x11111111`**: peso 1 en todos, como en la etapa 4 de Vitis.
- **CR** de cada canal: el coalescing en 1 (`[23:16]`) y, en S2MM, el *packet drop* en 1
  (`[15:8]`). Son los valores de Vitis sin el bit 0 (`Fetch`), porque aún no arrancamos nada.
- **SR** = `0x0001_0001` (`0x0001_0101` en S2MM): el contador de coalescing en 1 y el **bit 0
  a 1**. En Vitis ese bit también estaba a 1 al terminar (`0x00010021`). Lo más probable es que
  indique que el canal está **ocioso** (sin descriptores pendientes); habrá que confirmarlo con
  la PG288.

## 4.2 Etapa 2 — Un canal en loopback

La misma prueba que la etapa 1 de Vitis: canal 1, 8 paquetes de 1 KB, **un descriptor por
paquete**.

### Celda 3 — El descriptor y el arranque de un canal

Cada descriptor ocupa 16 palabras de 32 bits: `0x40` bytes, la alineación que pide el MCDMA.
Una cadena de N descriptores es un arreglo `numpy` de `N × 16`. Los índices de palabra son los
offsets del descriptor divididos entre 4.

Los buffers de un canal son **un solo `allocate()`** de `N × palabras`: el descriptor *i* apunta
a la fila *i*. En TX cada descriptor lleva SOF + EOF y el sideband `TID` = canal, `TUSER` =
número de paquete, como en Vitis.

```python
BD_WORDS = 16                  # 0x40 bytes per descriptor (required alignment)
NXTDESC        = 0x00 // 4
BUFFER_ADDRESS = 0x08 // 4
CONTROL        = 0x14 // 4
TX_SIDEBAND    = 0x18 // 4     # TX: TID [31:24], TUSER [15:0]
TX_STATUS      = 0x1C // 4
RX_STATUS      = 0x18 // 4     # RX: STATUS comes BEFORE the sideband
RX_SIDEBAND    = 0x1C // 4     # RX: TID [31:24], TDEST [19:16], TUSER [15:0]

CTRL_SOF  = 1 << 31            # not bits 27/26 as in the AXI DMA
CTRL_EOF  = 1 << 30
STS_CMPLT = 1 << 31
STS_ERR   = 7 << 28            # decode / slave / internal error
STS_RXSOF = 1 << 27
STS_RXEOF = 1 << 26
LEN_MASK  = (1 << 23) - 1      # c_sg_length_width = 23


def bd_addr(bds, i):
    """Physical address of descriptor i."""
    return bds.physical_address + i * BD_WORDS * 4


def build_chain(bufs, ch, tx):
    """One descriptor per packet (one row of bufs), chained in a ring."""
    n, words = bufs.shape
    pkt_bytes = words * 4
    bds = allocate(shape=(n, BD_WORDS), dtype=np.uint32)
    bds[:] = 0
    for i in range(n):
        bds[i, NXTDESC] = bd_addr(bds, (i + 1) % n)
        bds[i, BUFFER_ADDRESS] = bufs.physical_address + i * pkt_bytes
        if tx:
            bds[i, CONTROL] = pkt_bytes | CTRL_SOF | CTRL_EOF   # 1 packet = 1 BD
            bds[i, TX_SIDEBAND] = (ch << 24) | i                # TID = ch, TUSER = i
        else:
            bds[i, CONTROL] = pkt_bytes                         # buffer size
    bds.flush()                # the DMA reads the descriptors from DDR
    return bds


def start_chan(side, ch, bds):
    """Same order as XMcDma_ChanToHw in the Vitis driver."""
    mcdma.write(chan_reg(side, ch, CURDESC), bd_addr(bds, 0))                  # 1) first BD
    mcdma.write(side + CCR, mcdma.read(side + CCR) | CCR_RS)                    # 2) Run
    mcdma.write(chan_reg(side, ch, CR),
                mcdma.read(chan_reg(side, ch, CR)) | CR_FETCH)                  # 3) Fetch
    mcdma.write(chan_reg(side, ch, TAILDESC), bd_addr(bds, len(bds) - 1))       # 4) tail
    mcdma.write(side + CHEN, mcdma.read(side + CHEN) | (1 << (ch - 1)))         # 5) enable
```

### Celda 4 — La prueba completa

`run_loopback()` sirve para todas las etapas. Recibe un diccionario `{canal: paquetes}` y hace
lo siguiente:

1. Reset del MCDMA y, si se los das, programa los pesos WRR.
2. Por canal, llena los TX con el patrón `0xCCPPWWWW` (canal, paquete, palabra) y los RX con
   `0xDEADBEEF`, y arma las dos cadenas.
3. Arranca **primero todos los RX** y después los TX, seguidos.
4. **Polling**: espera el `Cmplt` del último descriptor RX de cada canal y anota cuándo llegó.
5. Revisa cada canal:
   - descriptores completos en TX y RX;
   - errores de DMA;
   - `TID` = canal y `TDEST` = canal − 1;
   - datos RX = TX.
6. Imprime los registros y **libera la memoria**: la CMA es limitada, así que no se acumula si
   ejecutas la celda muchas veces.

```python
def run_loopback(num_pkts, pkt_bytes, weights=None, verbose=False, timeout=2.0):
    """num_pkts = {channel: packets}. TX ch -> FIFO -> RX ch, by polling."""
    reset_mcdma()
    if weights:                                    # {channel: 1..15}
        wrr = mcdma.read(MM2S + TX_WRR)
        for ch, w in weights.items():
            wrr = (wrr & ~(0xF << 4 * (ch - 1))) | (w << 4 * (ch - 1))
        mcdma.write(MM2S + TX_WRR, wrr)

    words = pkt_bytes // 4
    tx_bufs, rx_bufs, tx_bds, rx_bds = {}, {}, {}, {}
    for ch, n in num_pkts.items():
        # Pattern 0xCCPPWWWW: channel, packet, word
        tx = allocate(shape=(n, words), dtype=np.uint32)
        tx[:] = ((ch << 24) | (np.arange(n, dtype=np.uint32)[:, None] << 16)
                 | (np.arange(words, dtype=np.uint32) & 0xFFFF))
        tx.flush()
        rx = allocate(shape=(n, words), dtype=np.uint32)
        rx[:] = 0xDEADBEEF
        rx.flush()
        tx_bufs[ch], rx_bufs[ch] = tx, rx
        tx_bds[ch] = build_chain(tx, ch, tx=True)
        rx_bds[ch] = build_chain(rx, ch, tx=False)

    for ch in num_pkts:                            # RX first
        start_chan(S2MM, ch, rx_bds[ch])
    t0 = time.perf_counter()
    for ch in num_pkts:                            # then the TX channels, back to back
        start_chan(MM2S, ch, tx_bds[ch])

    # Polling: when did the LAST RX descriptor of each channel complete?
    finished = {}
    while len(finished) < len(num_pkts) and time.perf_counter() - t0 < timeout:
        for ch in num_pkts:
            if ch not in finished:
                rx_bds[ch].invalidate()            # the DMA wrote STATUS in DDR
                if rx_bds[ch][-1, RX_STATUS] & STS_CMPLT:
                    finished[ch] = time.perf_counter() - t0

    failed = 0
    for ch, n in num_pkts.items():
        tx_bds[ch].invalidate()
        rx_bds[ch].invalidate()
        rx_bufs[ch].invalidate()                   # the CPU reads what the DMA wrote
        tx_ok = int(np.count_nonzero(tx_bds[ch][:, TX_STATUS] & STS_CMPLT))
        rx_ok = int(np.count_nonzero(rx_bds[ch][:, RX_STATUS] & STS_CMPLT))
        sb = rx_bds[ch][:, RX_SIDEBAND]
        bad_sb = int(np.count_nonzero(((sb >> 24) != ch) | (((sb >> 16) & 0xF) != ch - 1)))
        dma_err = int(np.count_nonzero((rx_bds[ch][:, RX_STATUS] & STS_ERR)
                                       | (tx_bds[ch][:, TX_STATUS] & STS_ERR)))
        errors = int(np.count_nonzero(rx_bufs[ch] != tx_bufs[ch]))
        t_us = f"{finished[ch] * 1e6:8.0f} us" if ch in finished else "   TIMEOUT"
        print(f"ch{ch}: TX {tx_ok}/{n}  RX {rx_ok}/{n}  finished {t_us}  "
              f"wrong TID/TDEST {bad_sb}  DMA errors {dma_err}  data errors {errors}")
        if verbose:
            for i in range(n):
                s, b = int(rx_bds[ch][i, RX_STATUS]), int(rx_bds[ch][i, RX_SIDEBAND])
                print(f"  RX BD {i} @0x{bd_addr(rx_bds[ch], i):08X}: STATUS 0x{s:08X} "
                      f"SOF={s >> 27 & 1} EOF={s >> 26 & 1} {s & LEN_MASK} bytes | "
                      f"TID {b >> 24} TDEST {b >> 16 & 0xF} TUSER {b & 0xFFFF}")
        if ch not in finished or tx_ok != n or rx_ok != n or bad_sb or dma_err or errors:
            failed += 1

    if len(finished) == len(num_pkts):
        total = pkt_bytes * sum(num_pkts.values())
        t_end = max(finished.values())
        print(f"{total} bytes in {t_end * 1e6:.0f} us -> {total / t_end / 1e6:.0f} MB/s "
              f"(includes Python polling)")
    show_regs(tuple(num_pkts))

    for buf in (list(tx_bufs.values()) + list(rx_bufs.values())
                + list(tx_bds.values()) + list(rx_bds.values())):
        buf.freebuffer()                           # CMA memory is limited
    print("PASS" if failed == 0 else f"FAIL: {failed} channel(s)")
```

### Celda 5 — Correr la etapa 2

```python
# Stage 2: channel 1 only, 8 packets of 1 KB (like Vitis stage 1)
run_loopback({1: 8}, 1024, verbose=True)
```

Salida obtenida en la PYNQ-Z2 (las direcciones cambian en cada ejecución):

```
ch1: TX 8/8  RX 8/8  finished     2621 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
  RX BD 0 @0x15850000: STATUS 0x8C000400 SOF=1 EOF=1 1024 bytes | TID 1 TDEST 0 TUSER 0
  RX BD 1 @0x15850040: STATUS 0x8C000400 SOF=1 EOF=1 1024 bytes | TID 1 TDEST 0 TUSER 1
  ...
  RX BD 7 @0x158501C0: STATUS 0x8C000400 SOF=1 EOF=1 1024 bytes | TID 1 TDEST 0 TUSER 7
8192 bytes in 2621 us -> 3 MB/s (includes Python polling)
MM2S: CCR 0x00010001  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000
TX_WRR 0x11111111
ch1: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
PASS
```

- **`STATUS 0x8C000400`** = `Cmplt` (bit 31) + `RXSOF` (27) + `RXEOF` (26) + `0x400` = 1024
  bytes. En Vitis veías `0x8C000000` porque el programa enmascaraba los bytes.
- **`TID 1 TDEST 0 TUSER 0..7`**: lo mismo que en la etapa 1 de Vitis.
- **CR `0x00010001` / `0x00010101`** y **`CHEN 0x1`**: los mismos valores que imprimía Vitis.
- **SR `0x0001_0021`**: bit 5 **IOC** a 1 (solo estado: la interrupción no está habilitada en el
  CR) y bit 0 a 1, **idéntico** a la etapa 1 de Vitis. El hardware hizo lo mismo; solo cambió quién
  escribió los descriptores.
- **Los descriptores RX están a `0x40` de distancia** (`0x15850000`, `…040`, `…080`): la
  alineación que pide el MCDMA.
- **El tiempo no mide el DMA**: 8 KB tardan unos 30 µs en el stream, y salieron **2,6 ms**. Es
  la latencia de Python: los `MMIO` del arranque y, sobre todo, el `invalidate()` antes de cada
  lectura del descriptor. Por eso la etapa 3 usa paquetes de 64 KB para medir algo.

## 4.3 Etapa 3 — Los 4 canales y el scheduler

### Celda 6 — 4 canales

La etapa 2 de Vitis desde Python: cada paquete debe caer en el canal RX de su `TDEST`.

```python
# Stage 3: the 4 channels, 8 packets of 1 KB each (like Vitis stage 2)
run_loopback({1: 8, 2: 8, 3: 8, 4: 8}, 1024)
```

Salida obtenida en la PYNQ-Z2:

```
ch1: TX 8/8  RX 8/8  finished     1139 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch2: TX 8/8  RX 8/8  finished     1406 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch3: TX 8/8  RX 8/8  finished     1653 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch4: TX 8/8  RX 8/8  finished     1897 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
32768 bytes in 1897 us -> 17 MB/s (includes Python polling)
MM2S: CCR 0x00010001  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000
TX_WRR 0x11111111
ch1: MM2S CR 0x00010001 SR 0x00010021 | S2MM CR 0x00010101 SR 0x00010121
...
PASS
```

- **`CHEN 0x0000000F`** y cada canal con su `TID`/`TDEST`: el enrutado de la etapa 2 de Vitis.
- **Los tiempos suben unos 250 µs por canal**, pero no porque los canales terminen en ese orden.
  Los 32 KB pasan por el stream en unos 110 µs, así que cuando Python mira, todo ya terminó.
  Esos 250 µs son lo que tarda **una vuelta del polling sobre un canal**, sobre todo el
  `invalidate()`. La celda 7 debe tenerlo en cuenta: su resolución es de aproximadamente 1 ms.

### Celda 7 — El WRR con paquetes grandes

Lo mismo que el experimento B2 de la etapa 4 de Vitis (peso 4 en el canal 1, 16 paquetes por
canal), pero con paquetes de **64 KB**. Así cada paquete tarda unos 200 µs en el stream, y el
polling de Python alcanza a ver **cuándo termina cada canal**. En total son 4 MB.

```python
# Stage 3, WRR: 16 packets of 64 KB per channel, weight 4 on channel 1
run_loopback({1: 16, 2: 16, 3: 16, 4: 16}, 64 * 1024, weights={1: 4, 2: 1, 3: 1, 4: 1})
```

Salida obtenida en la PYNQ-Z2:

```
ch1: TX 16/16  RX 16/16  finished     5332 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch2: TX 16/16  RX 16/16  finished    14463 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch3: TX 16/16  RX 16/16  finished    14806 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
ch4: TX 16/16  RX 16/16  finished    15349 us  wrong TID/TDEST 0  DMA errors 0  data errors 0
4194304 bytes in 15349 us -> 273 MB/s (includes Python polling)
MM2S: CCR 0x00010001  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x0000000F  ERR 0x00000000
TX_WRR 0x11111114
...
PASS
```

- **El canal 1 termina en 5,3 ms**, un tercio del total. Desde Python no vemos el orden de los
  paquetes, pero sí su efecto. En el experimento B2 de Vitis el canal 1 terminaba en el paquete
  22 de 64: 22/64 × ~14 ms ≈ 4,8 ms, que encaja con la resolución de ~1 ms del polling.
- **Los canales 2–4 terminan juntos al final** (14,5–15,3 ms). Las diferencias entre ellos son
  del orden de una vuelta de polling.
- **273 MB/s** con el polling incluido, frente a los ~306 MB/s de Vitis. 4 MB a 306 MB/s son
  13,7 ms; el resto (~1,6 ms) es el arranque desde Python y la última vuelta del polling.
- **`TX_WRR 0x11111114`**: peso 4 en el canal 1.

Experimento: quita `weights=...` (pesos 1 en todos) y vuelve a ejecutar. Los 4 canales deberían
terminar casi juntos. Después prueba `weights={1: 15, 2: 1, 3: 1, 4: 1}`.

## 4.4 Por qué aquí no hay interrupciones

En PYNQ, la clase `pynq.Interrupt` necesita que las interrupciones de la FPGA lleguen al PS a
través de un **AXI Interrupt Controller** (`axi_intc`). En nuestro block design las 8 salidas
del MCDMA van directo a `IRQ_F2P` por un `xlconcat`. Eso es lo correcto para bare-metal (cada
canal con su ID en el GIC), pero PYNQ no lo maneja.

Para usar interrupciones desde Python habría que poner un `axi_intc` entre el Concat y
`IRQ_F2P`. Queda como mejora para más adelante; para aprender los descriptores, el polling es
suficiente.

## Checklist

- [x] 4.0: `mcdma.bit` y `mcdma.hwh` en la placa; notebook creado.
- [x] Etapa 1: `axi_mcdma_0` en `0x43C00000`; tras el reset `Halted`, `CHEN 0x1` (valor de reset), `TX_WRR 0x11111111`.
- [x] Etapa 2: canal 1, 8 RX con `0x8C000400`, `TID 1 TDEST 0 TUSER 0..7`, PASS.
- [x] Etapa 3: 4 canales con `TID`/`TDEST` correctos, `CHEN 0xF`, PASS.
- [x] Etapa 3, WRR: con peso 4 el canal 1 termina en 5,3 ms de 15,3; 273 MB/s con el polling.
