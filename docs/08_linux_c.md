# 8. Iteración 3: el MCDMA desde C en Linux, sin driver

Mismo bitstream de las rampas (`mcdma_ramp`), mismo MCDMA, pero ahora lo maneja un **programa en C
que corre en el Linux de PYNQ**, en espacio de usuario: sin el driver `xilinx_dma` del kernel, sin
Python y sin Vitis. Es el paso previo a PetaLinux: allí cambiará solo la forma de conseguir la
memoria.

## Qué cambia respecto a Vitis bare-metal

| Tema | Vitis bare-metal | C en Linux (usuario) |
|---|---|---|
| Registros del MCDMA y el GPIO | Direcciones físicas, directas | `mmap()` de **`/dev/mem`**: el programa ve una dirección **virtual** de esa ventana |
| Memoria para descriptores y buffers | Cualquier arreglo en la DDR | Tiene que ser **físicamente contigua** y hay que saber su **dirección física**: en PYNQ la da **XRT** (la CMA, como `allocate()`) |
| Direcciones en los descriptores | La misma para la CPU y el DMA | **Dos direcciones por bloque**: la virtual para leer/escribir desde C, la **física** para `NXTDESC`, `BUFFER_ADDRESS`, `CURDESC` y `TAILDESC` |
| Caché | `Xil_DCacheFlush/Invalidate` | La memoria se mapea **sin caché**: no hay que hacer nada |
| Permisos | Todo vale | Hace falta **root** (`sudo`) para `/dev/mem` |

Por eso el driver `xmcdma` de Vitis no sirve tal cual: guarda punteros de la CPU en `NXTDESC`, y
aquí el puntero de la CPU (virtual) y el del DMA (físico) son distintos.

## De dónde sale la memoria DMA

Hay tres formas de conseguir, desde espacio de usuario, memoria contigua con su dirección física:

| Opción | En esta imagen de PYNQ (3.1.1, kernel 6.6.10) |
|---|---|
| Módulo **u-dma-buf** | **No compila.** El kernel se compiló con GCC 12.2 y el `gcc` de Ubuntu es el 11 (no entiende `-ftrivial-auto-var-init`); con `gcc-12` faltan headers generados (`asm/bitsperlong.h`), y `make modules_prepare` entra en una recursión infinita: el `/lib/modules/.../build` de la imagen no es un árbol de kernel completo |
| **`/dev/dma_heap`** (asignador estándar de Linux) | No está en este kernel |
| **XRT** (driver `zocl`), lo que usa PYNQ por dentro | **Sí.** Es lo que usamos |

Con XRT, `xrtBOAlloc()` reserva un buffer de la CMA, `xrtBOMap()` lo mapea en el programa y
`xrtBOAddress()` devuelve su dirección física. En el código de `zocl` (XRT 2.17) se ve que un
buffer **normal** (no `cacheable`) se mapea con `dma_mmap_wc`, es decir, **sin caché**; y que si el
banco de memoria pedido no existe en el xclbin cargado, reserva de la CMA igual (con un aviso en
`dmesg`).

**u-dma-buf queda para PetaLinux.** Está en el repo como submódulo (`Linux/udmabuf`, `v5.9.0`).
En PetaLinux se compila como receta de Yocto, con el árbol del kernel completo, y sustituirá a XRT
en la capa de plataforma.

## La librería

Son dos capas, para que pasar a PetaLinux cambie solo la de abajo:

```
ramp_test.c        la prueba (como la etapa 1 de Vitis)
mcdma_user.c/.h    capa MCDMA: reset, cadena de descriptores, arranque del canal
pynq_mem.c         capa de plataforma: /dev/mem (registros) y XRT (memoria DMA)
```

Todo va en el repo, en **`Linux/mcdma_user/`**, y se compila en la placa con su `gcc`.

## 8.0 Preparar la placa

### Liberar la CMA

En Jupyter, pestaña **Running → Shut Down All**. Después, en una terminal de la placa:

```bash
grep -i cma /proc/meminfo
```

Con los kernels apagados quedaron ~49 MB libres de 128. Sobra: la etapa 1 pide 4 MB.

### Headers de XRT

En la placa:

```bash
ls /usr/include/xrt/ | head
ls /usr/include/uuid/uuid.h || sudo apt install -y uuid-dev
```

Los headers de XRT ya vienen con PYNQ (`/usr/include/xrt`). Uno de ellos incluye
`uuid/uuid.h`, del paquete `uuid-dev`: si no está, el `apt` lo instala (la fecha de la placa tiene
que estar bien, ver abajo).

**La fecha.** La placa no tiene batería de reloj; si no sincronizó por NTP, arranca con una fecha
vieja y fallan `git clone` (`server certificate verification failed`) y `apt update`
(`Release file is not valid yet`). Revisa con `date` y corrige con, por ejemplo,
`sudo date -s "2026-12-14 15:00"`.

### Cargar el overlay

El programa en C no programa el PL: lo hace PYNQ, que además pone FCLK0 a 100 MHz según el
`.hwh`. No hace falta abrir Jupyter: basta el Python de PYNQ desde la terminal. Crea en
`Linux/mcdma_user/` el script **`load_overlay.sh`**:

```bash
#!/bin/bash
# Load mcdma_ramp.bit with PYNQ from the command line (no Jupyter). Run with sudo.
set -e
source /etc/profile.d/pynq_venv.sh
source /etc/profile.d/xrt_setup.sh 2>/dev/null || true
python3 -c "from pynq import Overlay; Overlay('${1:-/home/xilinx/jupyter_notebooks/mcdma_ramp/mcdma_ramp.bit}'); print('overlay loaded')"
```

y en la placa, una vez después de cada arranque (o si otro programa cargó otro bitstream):

```bash
sudo bash load_overlay.sh
```

Debe imprimir `overlay loaded`. Por defecto carga `~/jupyter_notebooks/mcdma_ramp/mcdma_ramp.bit`
(con su `.hwh` al lado, que PYNQ necesita); otra ruta se pasa como argumento. Si da
`Bitstream file ... does not exist`, búscalo con `find /home/xilinx -name 'mcdma_ramp.*'`.

Así no queda ningún kernel de Jupyter reteniendo CMA ni tocando el MCDMA. En PetaLinux esto se
hará con `fpgautil` y un `.bin`, sin Python.

## 8.1 Etapa 1: una rampa, desde C

Igual que la etapa 1 de Vitis y la celda 4 del notebook: rampa 1, periodo 100 (1 µs por muestra),
8 paquetes de 2 KB, polling del último descriptor.

### Los archivos

Crea `Linux/mcdma_user/` en el repo con estos cinco archivos.

**`mcdma_user.h`** — los dos tipos de la plataforma (`mmio_t` para una ventana de registros,
`dmamem_t` para la memoria DMA) y lo del MCDMA (offsets, descriptor de 64 bytes, cadena):

```c
/*
 * mcdma_user.h - AXI MCDMA (S2MM) from Linux user space, without a kernel driver.
 *
 * Two layers:
 *   - Platform (pynq_mem.c): register windows through /dev/mem, and DMA memory
 *     from the CMA through XRT (the zocl driver, as PYNQ does). Every block has
 *     two addresses: a virtual one for the CPU and a physical one for the DMA.
 *     On PetaLinux only this layer changes (u-dma-buf).
 *   - MCDMA (mcdma_user.c): reset, descriptor chains, channel start.
 *     The descriptors (NXTDESC, BUFFER_ADDRESS) and the CURDESC/TAILDESC
 *     registers always hold PHYSICAL addresses.
 *
 * Offsets and bits from xmcdma_hw.h (Vitis driver mcdma_v1_7).
 */
#ifndef MCDMA_USER_H
#define MCDMA_USER_H

#include <stddef.h>
#include <stdint.h>

/* ---------------- Platform layer ---------------- */

/* A window of physical address space (registers of an IP) */
typedef struct {
    volatile uint32_t *regs;    /* virtual address */
    uint32_t phys;              /* physical base address */
    size_t size;
} mmio_t;

int  mmio_open(mmio_t *m, uint32_t phys, size_t size);
void mmio_close(mmio_t *m);

static inline uint32_t mmio_read(const mmio_t *m, uint32_t off)
{
    return m->regs[off / 4];
}

static inline void mmio_write(const mmio_t *m, uint32_t off, uint32_t val)
{
    m->regs[off / 4] = val;
}

/* DMA memory: one physically contiguous buffer, mapped without CPU cache,
   so no flush/invalidate is needed. Blocks are carved from it in order
   (bump allocator). */
typedef struct {
    void *dev, *bo;             /* platform handles (XRT device and buffer) */
    volatile uint8_t *virt;     /* virtual address of the whole buffer */
    uint32_t phys;              /* physical address of the whole buffer */
    size_t size;
    size_t used;
} dmamem_t;

int  dmamem_open(dmamem_t *d, size_t size);
void dmamem_close(dmamem_t *d);
/* Returns the virtual address of `bytes` bytes aligned to `align` (power of 2),
   and their physical address in *phys; NULL if the buffer is full. */
volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint32_t *phys);

/* ---------------- MCDMA layer (S2MM) ---------------- */

/* This design has S2MM only: its registers start at 0x500 */
#define MCDMA_S2MM          0x500
#define MCDMA_CCR           0x00    /* common control */
#define MCDMA_CSR           0x04    /* common status */
#define MCDMA_CHEN          0x08    /* channel enable, bit ch-1 */
#define MCDMA_ERR           0x10
#define MCDMA_CPKTDROP      0x14    /* packets dropped, all channels (not cleared on read) */
#define MCDMA_CR            0x40    /* per channel, + (ch-1) * 0x40 */
#define MCDMA_SR            0x44
#define MCDMA_CURDESC       0x48
#define MCDMA_TAILDESC      0x50
#define MCDMA_PKTDROP       0x58    /* packets dropped by the channel: CLEARED ON READ */

#define MCDMA_CCR_RS        (1u << 0)
#define MCDMA_CCR_RESET     (1u << 2)
#define MCDMA_CR_FETCH      (1u << 0)
#define MCDMA_CSR_HALTED    (1u << 0)
#define MCDMA_CSR_IDLE      (1u << 1)

#define S2MM_REG(off)        (MCDMA_S2MM + (off))
#define S2MM_CH_REG(ch, off) (MCDMA_S2MM + (off) + ((ch) - 1) * 0x40)

/* S2MM descriptor: 64 bytes, aligned to 64 */
typedef struct {
    uint32_t nxtdesc;           /* 0x00 physical address of the next descriptor */
    uint32_t nxtdesc_msb;       /* 0x04 */
    uint32_t buffer_address;    /* 0x08 physical address of the buffer */
    uint32_t buffer_address_msb;/* 0x0C */
    uint32_t reserved;          /* 0x10 */
    uint32_t control;           /* 0x14 buffer length in bytes */
    uint32_t status;            /* 0x18 written by the DMA */
    uint32_t sideband;          /* 0x1C TID [31:24], TDEST [19:16], TUSER [15:0] */
    uint32_t app[8];            /* 0x20 .. 0x3C */
} mcdma_bd_t;

#define BD_STS_CMPLT        0x80000000u
#define BD_STS_ERR          0x70000000u
#define BD_STS_SOF          0x08000000u
#define BD_STS_EOF          0x04000000u
#define BD_STS_LEN          0x007FFFFFu     /* bytes received */

/* A chain of n descriptors with one buffer of buf_bytes each (the last
   points back to the first, but TAILDESC stops the channel there) */
typedef struct {
    volatile mcdma_bd_t *bd;    /* n descriptors, virtual */
    uint32_t bd_phys;
    volatile uint32_t *buf;     /* n * buf_bytes, virtual */
    uint32_t buf_phys;
    int n;
    uint32_t buf_bytes;
} s2mm_chain_t;

int      mcdma_s2mm_reset(const mmio_t *mc);
int      s2mm_chain_init(s2mm_chain_t *c, dmamem_t *d, int n, uint32_t buf_bytes);
uint32_t s2mm_bd_phys(const s2mm_chain_t *c, int i);
void     mcdma_s2mm_start(const mmio_t *mc, int ch, const s2mm_chain_t *c);
void     mcdma_s2mm_print_regs(const mmio_t *mc, int nch);

#endif
```

**`pynq_mem.c`** — la capa de plataforma. `mmio_open()` mapea una ventana de `/dev/mem`;
`dmamem_open()` pide a XRT un buffer normal (sin caché) y guarda sus dos direcciones:

```c
/*
 * pynq_mem.c - Platform layer for the Linux of PYNQ: registers through
 * /dev/mem, DMA memory from the CMA through XRT (zocl), as PYNQ allocate()
 * does. A "normal" (not cacheable) XRT buffer is mapped write-combine, that
 * is, without CPU cache: no flush/invalidate is needed. Needs root (sudo).
 */
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xrt/xrt_device.h>
#include <xrt/xrt_bo.h>
#include "mcdma_user.h"

int mmio_open(mmio_t *m, uint32_t phys, size_t size)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC);     /* O_SYNC: uncached mapping */
    void *p;

    if (fd < 0) {
        perror("open /dev/mem");
        return -1;
    }
    p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, phys);
    close(fd);                                      /* the mapping stays valid */
    if (p == MAP_FAILED) {
        perror("mmap /dev/mem");
        return -1;
    }
    m->regs = p;
    m->phys = phys;
    m->size = size;
    return 0;
}

void mmio_close(mmio_t *m)
{
    munmap((void *)m->regs, m->size);
}

int dmamem_open(dmamem_t *d, size_t size)
{
    uint64_t phys;

    d->dev = xrtDeviceOpen(0);                      /* /dev/dri/renderD128 (zocl) */
    if (d->dev == NULL) {
        fprintf(stderr, "xrtDeviceOpen(0) failed\n");
        return -1;
    }
    /* flags 0 = normal (not cacheable): CMA, mapped without cache.
       Memory bank 0: if the loaded xclbin has no such bank, zocl uses CMA anyway. */
    d->bo = xrtBOAlloc(d->dev, size, 0, 0);
    if (d->bo == NULL) {
        fprintf(stderr, "xrtBOAlloc(%zu bytes) failed\n", size);
        xrtDeviceClose(d->dev);
        return -1;
    }
    d->virt = xrtBOMap(d->bo);
    phys = xrtBOAddress(d->bo);
    if (d->virt == NULL || phys > 0xFFFFFFFFu) {
        fprintf(stderr, "xrtBOMap/xrtBOAddress failed\n");
        dmamem_close(d);
        return -1;
    }
    d->phys = (uint32_t)phys;
    d->size = size;
    d->used = 0;
    return 0;
}

void dmamem_close(dmamem_t *d)
{
    xrtBOFree(d->bo);                               /* also unmaps it */
    xrtDeviceClose(d->dev);
}
```

**`mcdma_user.c`** — la capa MCDMA. Fíjate en `dmamem_alloc()`: cada bloque sale con su dirección
virtual (lo que devuelve) y su dirección física (`*phys`). `s2mm_chain_init()` escribe **solo
direcciones físicas** en los descriptores. Llena la memoria palabra por palabra, sin `memset`: en
memoria sin caché, las instrucciones que usa `memset` pueden fallar.

```c
/*
 * mcdma_user.c - MCDMA layer: works on whatever the platform layer gives
 * (register window + DMA memory with virtual and physical addresses).
 */
#include <stdio.h>
#include "mcdma_user.h"

volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint32_t *phys)
{
    size_t off = (d->used + align - 1) & ~(align - 1);

    if (off + bytes > d->size) {
        fprintf(stderr, "dmamem_alloc: %zu bytes do not fit (%zu of %zu used)\n",
                bytes, d->used, d->size);
        return NULL;
    }
    d->used = off + bytes;
    *phys = d->phys + (uint32_t)off;
    return d->virt + off;
}

int mcdma_s2mm_reset(const mmio_t *mc)
{
    mmio_write(mc, S2MM_REG(MCDMA_CCR), MCDMA_CCR_RESET);
    for (int i = 0; i < 100000; i++) {
        if (!(mmio_read(mc, S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RESET))
            return 0;
    }
    return -1;
}

uint32_t s2mm_bd_phys(const s2mm_chain_t *c, int i)
{
    return c->bd_phys + (uint32_t)i * sizeof(mcdma_bd_t);
}

int s2mm_chain_init(s2mm_chain_t *c, dmamem_t *d, int n, uint32_t buf_bytes)
{
    c->n = n;
    c->buf_bytes = buf_bytes;
    c->bd = dmamem_alloc(d, (size_t)n * sizeof(mcdma_bd_t), 64, &c->bd_phys);
    c->buf = dmamem_alloc(d, (size_t)n * buf_bytes, 64, &c->buf_phys);
    if (c->bd == NULL || c->buf == NULL)
        return -1;

    /* Word by word: the memory is uncached, so no memset/memcpy
       (they may use accesses that uncached memory does not accept) */
    for (int i = 0; i < n; i++) {
        volatile uint32_t *w = (volatile uint32_t *)&c->bd[i];
        for (unsigned k = 0; k < sizeof(mcdma_bd_t) / 4; k++)
            w[k] = 0;
        c->bd[i].nxtdesc = s2mm_bd_phys(c, (i + 1) % n);
        c->bd[i].buffer_address = c->buf_phys + (uint32_t)i * buf_bytes;
        c->bd[i].control = buf_bytes;
    }
    for (size_t k = 0; k < (size_t)n * buf_bytes / 4; k++)
        c->buf[k] = 0xDEADBEEF;
    return 0;
}

/* Same order as XMcDma_ChanToHw and the PYNQ notebook. TAILDESC = last BD:
   the channel stops there. */
void mcdma_s2mm_start(const mmio_t *mc, int ch, const s2mm_chain_t *c)
{
    __sync_synchronize();       /* descriptors in memory before the DMA reads them */
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_CURDESC), s2mm_bd_phys(c, 0));
    mmio_write(mc, S2MM_REG(MCDMA_CCR), mmio_read(mc, S2MM_REG(MCDMA_CCR)) | MCDMA_CCR_RS);
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_CR),
               mmio_read(mc, S2MM_CH_REG(ch, MCDMA_CR)) | MCDMA_CR_FETCH);
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), s2mm_bd_phys(c, c->n - 1));
    mmio_write(mc, S2MM_REG(MCDMA_CHEN),
               mmio_read(mc, S2MM_REG(MCDMA_CHEN)) | (1u << (ch - 1)));
}

/* Does not read PKTDROP per channel: it clears on read */
void mcdma_s2mm_print_regs(const mmio_t *mc, int nch)
{
    uint32_t csr = mmio_read(mc, S2MM_REG(MCDMA_CSR));

    printf("S2MM: CCR 0x%08X  CSR 0x%08X%s%s  CHEN 0x%08X  ERR 0x%08X  dropped (total) %u\n",
           mmio_read(mc, S2MM_REG(MCDMA_CCR)), csr,
           (csr & MCDMA_CSR_HALTED) ? " Halted" : "", (csr & MCDMA_CSR_IDLE) ? " Idle" : "",
           mmio_read(mc, S2MM_REG(MCDMA_CHEN)), mmio_read(mc, S2MM_REG(MCDMA_ERR)),
           mmio_read(mc, S2MM_REG(MCDMA_CPKTDROP)));
    for (int ch = 1; ch <= nch; ch++)
        printf("ch%d: CR 0x%08X  SR 0x%08X\n", ch,
               mmio_read(mc, S2MM_CH_REG(ch, MCDMA_CR)), mmio_read(mc, S2MM_CH_REG(ch, MCDMA_SR)));
}
```

**`ramp_test.c`** — la prueba. Revisa lo mismo que el notebook (estado, sideband, canal y
continuidad de las muestras) y además cuenta las **discontinuidades** (`gaps`): un salto hacia
adelante seguido de uno hacia atrás no cambia `samples lost`, pero sí `gaps`.

```c
/*
 * ramp_test.c - Iteration 3, stage 1: one PL ramp -> S2MM channel 1,
 * from C in Linux user space (/dev/mem + XRT), by polling.
 * The same test as Vitis stage 1 and PYNQ cell 4.
 *
 * Needs the overlay mcdma_ramp.bit loaded (PYNQ).
 * Build: make        Run: sudo ./ramp_test
 */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "mcdma_user.h"

#define MCDMA_PHYS      0x43C00000u
#define GPIO_PHYS       0x41200000u
#define WINDOW          0x10000u
#define DMA_BYTES       (4u << 20)  /* 4 MB of CMA for descriptors and buffers */

#define RAMP_CH         1
#define NUM_PKTS        8
#define PKT_WORDS       512         /* generic PKT_WORDS of axis_ramp */
#define RAMP_PERIOD     100         /* cycles of 10 ns per sample */

/* AXI GPIO: channel 1 (out) = ctrl of the 4 ramps, channel 2 (in) = overflows */
#define GPIO_DATA       0x00
#define GPIO2_DATA      0x08
#define CTRL_WORD(en, per)  ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static unsigned ramp_overflow(const mmio_t *gpio, int ch)
{
    return (mmio_read(gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFFu;
}

int main(void)
{
    mmio_t mcdma, gpio;
    dmamem_t mem;
    s2mm_chain_t rx;
    double t0, t1;
    int done = 0, bad = 0, tuser_wrong = 0, wrong_ch = 0, gaps = 0;
    uint32_t first = 0, prev = 0, dropped;
    long long lost = 0;

    printf("=== Iteration 3, stage 1: PL ramp -> S2MM ch%d, C in Linux user space ===\n", RAMP_CH);
    if (mmio_open(&mcdma, MCDMA_PHYS, WINDOW) || mmio_open(&gpio, GPIO_PHYS, WINDOW)
        || dmamem_open(&mem, DMA_BYTES))
        return 1;
    printf("MCDMA at 0x%08X, GPIO at 0x%08X (/dev/mem)\n", mcdma.phys, gpio.phys);
    printf("DMA memory (CMA through XRT): phys 0x%08X, %zu bytes, uncached\n", mem.phys, mem.size);

    /* 1. Ramps stopped, MCDMA reset */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma)) {
        printf("MCDMA reset did not finish\n");
        return 1;
    }
    printf("after reset:\n");
    mcdma_s2mm_print_regs(&mcdma, 1);

    /* 2. One descriptor per packet, at physical addresses of the DMA memory */
    if (s2mm_chain_init(&rx, &mem, NUM_PKTS, PKT_WORDS * 4))
        return 1;
    printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", RAMP_CH, NUM_PKTS, rx.bd_phys, rx.buf_phys);
    mcdma_s2mm_start(&mcdma, RAMP_CH, &rx);

    /* 3. Start the ramp, poll the last descriptor, stop the ramp
          (it finishes the packet in progress, which is dropped: no BD left) */
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(1u << (RAMP_CH - 1), RAMP_PERIOD));
    while (!(rx.bd[NUM_PKTS - 1].status & BD_STS_CMPLT) && now_us() - t0 < 1e6)
        ;
    t1 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    usleep(2000);

    /* 4. Check descriptors, sideband and samples */
    for (int i = 0; i < NUM_PKTS; i++) {
        uint32_t sts = rx.bd[i].status, sb = rx.bd[i].sideband;
        volatile uint32_t *d = rx.buf + i * PKT_WORDS;

        if (sts & BD_STS_CMPLT)
            done++;
        if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF)
            || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != RAMP_CH
            || ((sb >> 16) & 0xF) != RAMP_CH - 1)
            bad++;
        if ((sb & 0xFFFF) != (uint32_t)i)
            tuser_wrong++;
        for (int k = 0; k < PKT_WORDS; k++) {
            uint32_t w = d[k], s = w & 0x0FFFFFFF;     /* TDATA = channel [31:28] & sample [27:0] */

            if ((w >> 28) != RAMP_CH)
                wrong_ch++;
            if (i == 0 && k == 0) {
                first = s;
            } else if (s != prev + 1) {                 /* a discontinuity */
                gaps++;
                if (s > prev)
                    lost += s - prev - 1;               /* samples that never arrived */
            }
            prev = s;
        }
        printf("  BD %d: STATUS 0x%08X %u bytes | TID %u TDEST %u TUSER %u | 0x%08X .. 0x%08X\n",
               i, sts, sts & BD_STS_LEN, sb >> 24, (sb >> 16) & 0xF, sb & 0xFFFF,
               d[0], d[PKT_WORDS - 1]);
    }
    dropped = mmio_read(&mcdma, S2MM_CH_REG(RAMP_CH, MCDMA_PKTDROP));   /* read once: it clears */
    printf("ch%d: %d/%d packets in %.0f us (ramp alone %d us), bad %d, TUSER wrong %d, "
           "wrong channel %d, first sample %u, gaps %d, samples lost %lld, ramp overflow %u, "
           "dropped after the last BD %u\n",
           RAMP_CH, done, NUM_PKTS, t1 - t0, NUM_PKTS * PKT_WORDS * RAMP_PERIOD / 100, bad,
           tuser_wrong, wrong_ch, first, gaps, lost, ramp_overflow(&gpio, RAMP_CH), dropped);
    mcdma_s2mm_print_regs(&mcdma, 1);

    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (done == NUM_PKTS && !bad && !tuser_wrong && !wrong_ch && first == 0 && !gaps) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}
```

**`Makefile`** (la línea de la receta empieza con un **tabulador**, no con espacios).
`-I/usr/include/xrt` sirve tanto si los headers están en `/usr/include/xrt/xrt/` como en
`/usr/include/xrt/`; `-lxrt_coreutil` es la librería de la API de XRT:

```make
# Build on the board (PYNQ Linux, gcc): make        Run: sudo ./ramp_test
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I/usr/include/xrt
LDLIBS += -lxrt_coreutil

ramp_test: ramp_test.c mcdma_user.c pynq_mem.c mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ ramp_test.c mcdma_user.c pynq_mem.c $(LDLIBS)

clean:
	rm -f ramp_test

.PHONY: clean
```

### Compilar y correr

Copia la carpeta a la placa desde **Git Bash**, en la raíz del repo:

```bash
scp -r Linux/mcdma_user xilinx@pynq:~/
```

> Si `scp` dice `REMOTE HOST IDENTIFICATION HAS CHANGED` (la Z1 y la Z2 se llaman las dos `pynq`),
> comprueba en la placa la huella con `ssh-keygen -lf /etc/ssh/ssh_host_ecdsa_key.pub`; si es la
> del aviso, borra la clave vieja en el PC con `ssh-keygen -R pynq` y repite. Mientras tanto,
> `xilinx@192.168.137.129` funciona.

Y en la placa:

```bash
cd ~/mcdma_user
make
sudo ./ramp_test
```

### Salida esperada

Probada en el PC contra un **modelo simulado** del MCDMA y de la rampa (las direcciones físicas
son las del modelo; en la placa salen las que dé XRT):

```
=== Iteration 3, stage 1: PL ramp -> S2MM ch1, C in Linux user space ===
MCDMA at 0x43C00000, GPIO at 0x41200000 (/dev/mem)
DMA memory (CMA through XRT): phys 0x1E900000, 4194304 bytes, uncached
after reset:
S2MM: CCR 0x00010100  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010100  SR 0x00010101
ch1: 8 BDs at 0x1E900000, buffers at 0x1E900200
  BD 0: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 0 | 0x10000000 .. 0x100001FF
  BD 1: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 1 | 0x10000200 .. 0x100003FF
  ...
  BD 7: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 7 | 0x10000E00 .. 0x10000FFF
ch1: 8/8 packets in 4097 us (ramp alone 4096 us), bad 0, TUSER wrong 0, wrong channel 0, first sample 0, gaps 0, samples lost 0, ramp overflow 0, dropped after the last BD 1
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000  dropped (total) 1
ch1: CR 0x00010101  SR 0x00010131
PASS
```

Qué espero en la placa:

- **Registros iguales a Vitis y a PYNQ**: tras el reset `CCR 0x00010100`, `Halted`, `CHEN 0x1`; al
  final `CSR Idle`, `SR 0x00010131` (bit 4 = *packet drop*).
- **`STATUS 0x8C000800`** como en PYNQ (`Cmplt` + `RXSOF` + `RXEOF` + 2048 bytes).
- **Unos 4100 µs**, como Vitis (4107), no como PYNQ (5331). En C el polling lee el descriptor sin
  caché, sin `invalidate()`, en un bucle cerrado: ve el `Cmplt` microsegundos después de que el DMA
  lo escribe. Linux puede interrumpir el bucle (otro proceso, una interrupción), así que unas
  decenas de µs de más son normales.
- **1 descartado**: el 9.º paquete, que la rampa termina después de parar (como la etapa 2 de
  Vitis).
- **Dirección física** dentro de la DDR (por debajo de `0x20000000`: la DDR es de 512 MB). En `sudo dmesg | tail`
  puede aparecer `Allocating BO from CMA for invalid or unused memory index[0]`: es el aviso de
  `zocl` del que hablamos arriba, normal.
- Si sale `open /dev/mem: Permission denied`, falta el `sudo`. Si `make` dice
  `uuid/uuid.h: No such file`, falta `uuid-dev`.

### Resultado en la placa

`make` compiló y enlazó sin warnings con el `gcc` 11.2 de la placa. La salida, idéntica a la
esperada salvo la dirección física y el tiempo:

```
DMA memory (CMA through XRT): phys 0x15900000, 4194304 bytes, uncached
...
ch1: 8 BDs at 0x15900000, buffers at 0x15900200
  BD 0: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 0 | 0x10000000 .. 0x100001FF
  ...
  BD 7: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 7 | 0x10000E00 .. 0x10000FFF
ch1: 8/8 packets in 4106 us (ramp alone 4096 us), bad 0, TUSER wrong 0, wrong channel 0, first sample 0, gaps 0, samples lost 0, ramp overflow 0, dropped after the last BD 1
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000  dropped (total) 1
ch1: CR 0x00010101  SR 0x00010131
PASS
```

| | Vitis bare-metal | PYNQ (Python) | C en Linux |
|---|---|---|---|
| Tiempo hasta ver el último `Cmplt` | 4107 µs | 5331 µs | **4106 µs** |
| Descartados al parar | 1 | 3 | **1** |

- **4106 µs**: la rampa tarda 4096 µs y la latencia de ver el `Cmplt` es de ~10 µs. Desde Linux,
  en espacio de usuario, el polling sobre memoria sin caché va tan rápido como en bare-metal;
  PYNQ perdía ~1,2 ms en los `invalidate()`.
- **`phys 0x15900000`**: un buffer de la CMA que dio XRT. Los descriptores tienen esa dirección
  física y el DMA escribió justo ahí: la separación virtual/física funciona.

**Dos tropiezos al escribir los archivos**: un `.c` con el nombre mal escrito (`mcmda_user.c`:
`make` dice `No rule to make target 'mcdma_user.c'`) y finales de línea **CRLF** del editor de
Windows. Al `gcc` y al `make` de la placa no les afectó, pero el repo pide LF (`.gitattributes`);
en VS Code se cambia abajo a la derecha (**CRLF → LF**), o con `sed -i 's/\r$//' <archivos>`.

## 8.2 Etapa 2: las cuatro rampas en streaming continuo

Lo mismo que la etapa 3 de Vitis, pero **por polling** en vez de interrupciones: las 4 rampas a
periodo 8 (50 MB/s cada una, 200 MB/s en total), 2000 paquetes por canal, y cada canal con un
**anillo** de descriptores que se devuelven al DMA en cuanto se revisan.

### Cómo se re-arma un descriptor con el canal en marcha

En Vitis usábamos `XMcDma_ChanSubmit` + `XMcdma_UpdateChanTDesc`. Sin driver son dos pasos:

1. **Borrar el `STATUS` del descriptor** (y el sideband). El MCDMA **no acepta un descriptor con
   `Cmplt` puesto**: si lo encuentra al recorrer el anillo, lo toma como error y se detiene.
2. **Mover `TAILDESC` a ese descriptor** (dirección física). No se toca `CURDESC`: el DMA lo está
   usando. `TAILDESC` le dice hasta dónde puede llegar; como devolvemos los descriptores en orden,
   la cola siempre va justo detrás del que el DMA tiene por delante.

Si el programa se retrasa (Linux lo saca de la CPU) y el DMA alcanza la cola, el canal queda
*idle* y los paquetes siguientes **se descartan** (los cuenta `PKTDROP`, como en el exp. B). Por
eso el anillo es de **128 descriptores**: a 50 MB/s por canal llega un paquete cada 41 µs, así que
128 son **5,2 ms** de margen. Memoria: 4 × 128 × (64 + 2048) B ≈ 1 MB de los 4 MB.

Mientras corre, el programa ocupa **un núcleo al 100 %** en el bucle de polling: es el precio de
no usar interrupciones (en PetaLinux las tendremos con UIO).

### Cambio 1 — `mcdma_user.h`: el prototipo

Pega esto debajo de la línea de `mcdma_s2mm_start`:

```c
void     s2mm_rearm(const mmio_t *mc, int ch, const s2mm_chain_t *c, int i);
```

### Cambio 2 — `mcdma_user.c`: la función

Pega esto debajo de la función `mcdma_s2mm_start` (antes de `mcdma_s2mm_print_regs`):

```c
/* Give descriptor i back to the DMA while the channel runs: clear its status
   (the DMA refuses a descriptor that is already Cmplt) and move TAILDESC to it.
   CURDESC is not touched: the DMA is using it (as XMcdma_UpdateChanTDesc). */
void s2mm_rearm(const mmio_t *mc, int ch, const s2mm_chain_t *c, int i)
{
    c->bd[i].status = 0;
    c->bd[i].sideband = 0;
    __sync_synchronize();       /* the cleared status before the new tail */
    mmio_write(mc, S2MM_CH_REG(ch, MCDMA_TAILDESC), s2mm_bd_phys(c, i));
}
```

### Cambio 3 — archivo nuevo `stream_test.c`

El bucle principal recorre los 4 canales; en cada uno mira **solo el siguiente descriptor** que
debe completarse (`next[ch]`). Si ya tiene `Cmplt`, revisa el paquete y lo devuelve al DMA. Como
en Vitis, de cada paquete lee solo la **primera y la última palabra** (cada lectura sin caché
cuesta): la continuidad entre paquetes (`first` = la siguiente esperada) y dentro del paquete
(`last − first = 511`) basta para ver cualquier pérdida. Un salto de `TUSER` es un paquete entero
descartado. Cuando un canal completa sus 2000 paquetes, apaga su rampa.

```c
/*
 * stream_test.c - Iteration 3, stage 2: the four PL ramps -> S2MM ch1..4,
 * continuous, from C in Linux user space, by polling.
 * Each channel has a ring of RING_BDS descriptors. When one completes, the
 * packet is checked (status, sideband, first and last sample) and the
 * descriptor goes back to the DMA at once (s2mm_rearm). Like Vitis stage 3,
 * but polling instead of interrupts.
 *
 * Needs the overlay loaded (sudo bash load_overlay.sh).
 * Build: make        Run: sudo ./stream_test
 */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "mcdma_user.h"

#define MCDMA_PHYS      0x43C00000u
#define GPIO_PHYS       0x41200000u
#define WINDOW          0x10000u
#define DMA_BYTES       (4u << 20)

#define NUM_RAMPS       4
#define RING_BDS        128         /* descriptors (and 2 KB buffers) per channel: 5 ms of margin */
#define RUN_PKTS        2000        /* packets checked per channel */
#define PKT_WORDS       512
#define RAMP_PERIOD     8           /* 80 ns per sample: 50 MB/s per ramp, 200 MB/s in all */

#define GPIO_DATA       0x00
#define GPIO2_DATA      0x08
#define CTRL_WORD(en, per)  ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

int main(void)
{
    mmio_t mcdma, gpio;
    dmamem_t mem;
    s2mm_chain_t rx[NUM_RAMPS + 1];
    int next[NUM_RAMPS + 1] = {0};          /* next descriptor to complete, per channel */
    int pkts[NUM_RAMPS + 1] = {0}, bad[NUM_RAMPS + 1] = {0};
    int tuser_jumps[NUM_RAMPS + 1] = {0}, gaps[NUM_RAMPS + 1] = {0};
    uint32_t next_tuser[NUM_RAMPS + 1] = {0}, next_sample[NUM_RAMPS + 1] = {0};
    double t_done[NUM_RAMPS + 1] = {0};
    uint32_t mask = (1u << NUM_RAMPS) - 1, dropped_total, ovf;
    int running = NUM_RAMPS, failed = 0;
    double t0, t_end = 0;

    printf("=== Iteration 3, stage 2: %d PL ramps -> S2MM ch1..%d, ring of %d BDs per channel (polling) ===\n",
           NUM_RAMPS, NUM_RAMPS, RING_BDS);
    if (mmio_open(&mcdma, MCDMA_PHYS, WINDOW) || mmio_open(&gpio, GPIO_PHYS, WINDOW)
        || dmamem_open(&mem, DMA_BYTES))
        return 1;

    /* 1. Ramps stopped, MCDMA reset */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma)) {
        printf("MCDMA reset did not finish\n");
        return 1;
    }

    /* 2. One ring per channel, all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++) {
        if (s2mm_chain_init(&rx[ch], &mem, RING_BDS, PKT_WORDS * 4))
            return 1;
        mcdma_s2mm_start(&mcdma, ch, &rx[ch]);
        printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", ch, RING_BDS, rx[ch].bd_phys, rx[ch].buf_phys);
    }
    printf("period %d (%d ns per sample), %d packets of %d bytes per channel: ramps alone %d us\n",
           RAMP_PERIOD, RAMP_PERIOD * 10, RUN_PKTS, PKT_WORDS * 4, RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100);

    /* 3. Start the four ramps together, then poll the rings */
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
    while (running > 0 && now_us() - t0 < 2e6) {
        for (int ch = 1; ch <= NUM_RAMPS; ch++) {
            s2mm_chain_t *c = &rx[ch];
            int i = next[ch];
            uint32_t sts, sb, first, last;
            volatile uint32_t *w;

            if (pkts[ch] == RUN_PKTS || !(c->bd[i].status & BD_STS_CMPLT))
                continue;

            sts = c->bd[i].status;
            sb = c->bd[i].sideband;
            w = c->buf + i * PKT_WORDS;
            first = w[0];                       /* only the first and the last word: */
            last = w[PKT_WORDS - 1];            /* uncached reads are slow */

            if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF)
                || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != (uint32_t)ch
                || ((sb >> 16) & 0xF) != (uint32_t)(ch - 1) || (first >> 28) != (uint32_t)ch
                || (last >> 28) != (uint32_t)ch)
                bad[ch]++;
            if ((sb & 0xFFFF) != (next_tuser[ch] & 0xFFFF))
                tuser_jumps[ch]++;              /* whole packets missing (dropped) */
            next_tuser[ch] = (sb & 0xFFFF) + 1;
            first &= 0x0FFFFFFF;
            last &= 0x0FFFFFFF;
            if (first != next_sample[ch] || last != first + PKT_WORDS - 1)
                gaps[ch]++;                     /* samples missing before or inside */
            next_sample[ch] = last + 1;

            s2mm_rearm(&mcdma, ch, c, i);       /* the descriptor goes back at once */
            next[ch] = (i + 1) % RING_BDS;
            if (++pkts[ch] == RUN_PKTS) {       /* this ramp is done: stop it */
                t_done[ch] = now_us() - t0;
                mask &= ~(1u << (ch - 1));
                mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
                running--;
                if (t_done[ch] > t_end)
                    t_end = t_done[ch];
            }
        }
    }
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (running > 0)
        t_end = now_us() - t0;          /* timeout: some channel did not finish */
    usleep(2000);       /* each ramp ends its packet: it lands in a free descriptor */

    /* 4. Results */
    for (int ch = 1; ch <= NUM_RAMPS; ch++) {
        ovf = (mmio_read(&gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFF;
        printf("ch%d: %d/%d packets, done at %.0f us, bad %d, TUSER jumps %d, gaps %d, "
               "last sample %u, ramp overflow %u\n",
               ch, pkts[ch], RUN_PKTS, t_done[ch], bad[ch], tuser_jumps[ch], gaps[ch],
               next_sample[ch] - 1, ovf);
        if (pkts[ch] != RUN_PKTS || bad[ch] || tuser_jumps[ch] || gaps[ch]
            || next_sample[ch] != (uint32_t)RUN_PKTS * PKT_WORDS)
            failed++;
    }
    dropped_total = mmio_read(&mcdma, S2MM_REG(MCDMA_CPKTDROP));
    printf("total: %d packets, %u bytes in %.0f us = %.0f MB/s, dropped by S2MM %u\n",
           NUM_RAMPS * RUN_PKTS, (unsigned)(NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4), t_end,
           NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4 / t_end, dropped_total);
    mcdma_s2mm_print_regs(&mcdma, NUM_RAMPS);

    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (failed || dropped_total) {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
```

### Cambio 4 — `Makefile`: dos programas

Reemplázalo entero (recetas con **tabulador**). `make` compila ahora los dos:

```make
# Build on the board (PYNQ Linux, gcc): make        Run: sudo ./ramp_test, sudo ./stream_test
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I/usr/include/xrt
LDLIBS += -lxrt_coreutil
LIB = mcdma_user.c pynq_mem.c

all: ramp_test stream_test

ramp_test: ramp_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ ramp_test.c $(LIB) $(LDLIBS)

stream_test: stream_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ stream_test.c $(LIB) $(LDLIBS)

clean:
	rm -f ramp_test stream_test

.PHONY: all clean
```

### Compilar y correr

Copia la carpeta a la placa (Git Bash, raíz del repo) y en la placa:

```bash
scp -r Linux/mcdma_user xilinx@192.168.137.129:~/
```

```bash
cd ~/mcdma_user
make
sudo bash load_overlay.sh      # si la placa se reinició desde la última vez
sudo ./stream_test
```

### Salida esperada

Probada contra el modelo simulado del MCDMA (direcciones del modelo), que ahora también modela
el re-armado: un descriptor con `Cmplt` puesto da error, y un canal *idle* sigue cuando se mueve
`TAILDESC`:

```
=== Iteration 3, stage 2: 4 PL ramps -> S2MM ch1..4, ring of 128 BDs per channel (polling) ===
ch1: 128 BDs at 0x1E900000, buffers at 0x1E902000
ch2: 128 BDs at 0x1E942000, buffers at 0x1E944000
ch3: 128 BDs at 0x1E984000, buffers at 0x1E986000
ch4: 128 BDs at 0x1E9C6000, buffers at 0x1E9C8000
period 8 (80 ns per sample), 2000 packets of 2048 bytes per channel: ramps alone 81920 us
ch1: 2000/2000 packets, done at 81921 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch2: 2000/2000 packets, done at 81922 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch3: 2000/2000 packets, done at 81922 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch4: 2000/2000 packets, done at 81922 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
total: 8000 packets, 16384000 bytes in 81922 us = 200 MB/s, dropped by S2MM 0
S2MM: CCR 0x00010101  CSR 0x00000000  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010101  SR 0x00010101
ch2: CR 0x00010101  SR 0x00010101
ch3: CR 0x00010101  SR 0x00010101
ch4: CR 0x00010101  SR 0x00010101
PASS
```

Qué espero en la placa:

- **PASS**, 4 × 2000/2000, `bad`, `TUSER jumps` y `gaps` en 0, última muestra 1 023 999
  (2000 × 512 − 1), **0 descartados**.
- **~81 920 µs** por canal (lo que tardan las rampas) y **~200 MB/s**: el DMA va sobrado (sostiene
  ~354 MB/s) y la CPU también (un paquete cada ~10 µs entre los 4 canales). En Vitis fueron
  82 000 µs.
- `CSR 0x00000000`: ni *halted* ni *idle*, porque los anillos siguen armados al terminar.
- En el `SR` de cada canal pueden aparecer bits de interrupción (`IOC`) aunque las
  interrupciones estén apagadas: el estado se marca igual (como el *Delay* de la etapa 3 de Vitis).
  No los usamos.

**Qué probé:** compila sin warnings para la placa (`arm-linux-gnueabihf-gcc` 11.2, -O0 y -O2) y da
PASS 3 de 3 contra el modelo. El modelo detecta estos errores (*mutantes*): no borrar el `STATUS`
(el DMA encuentra un `Cmplt`), no re-armar (el canal se queda *idle* y descarta), `TAILDESC` con la
dirección virtual y `next[ch]` sin dar la vuelta al anillo. **No probé** lo que solo hay en la placa:
que Linux no saque el programa de la CPU más de 5 ms seguidos.

### Resultado en la placa

```
ch1: 2000/2000 packets, done at 81948 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch2: 2000/2000 packets, done at 81936 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch3: 2000/2000 packets, done at 81943 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch4: 2000/2000 packets, done at 81932 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
total: 8000 packets, 16384000 bytes in 81948 us = 200 MB/s, dropped by S2MM 0
S2MM: CCR 0x00010101  CSR 0x00000000  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010101  SR 0x00010120
...
PASS
```

- **PASS en la primera corrida**: 16 MB, 0 descartados, 0 muestras perdidas. Linux nunca dejó que
  el DMA alcanzara la cola del anillo.
- **81 932–81 948 µs**: entre 12 y 28 µs después de que acaban las rampas (81 920). En Vitis, con
  interrupciones y coalescing 8, fueron 82 000 µs.
- **`SR 0x00010120`**: el bit 0 (canal *idle*, que en la etapa 1 estaba puesto) ahora está en 0,
  porque el anillo sigue armado; el bit 5 es `IOC` (`XMCDMA_IRQ_IOC_MASK` = 0x20): el canal marca
  la interrupción de fin de paquete aunque esté apagada, y nadie la borra. Ya no hay bit 4 (*packet
  drop*).

### Experimento F: subir el caudal

Cambia `RAMP_PERIOD` (y `make`):

| Periodo | Caudal pedido | Predicción |
|---|---|---|
| 6 | 267 MB/s | PASS, ~61 440 µs |
| 5 | 320 MB/s | PASS, ~51 200 µs (en Vitis, el límite sin pérdidas) |
| 4 | 400 MB/s | **FAIL** con `gaps`: el S2MM sostiene ~354 MB/s, así que se pierden muestras **dentro** de los paquetes (la FIFO de la rampa se llena), no paquetes enteros; ~11 % de las muestras |

Con P = 4 la CPU tiene que atender un paquete cada ~5 µs. Si además aparecen `TUSER jumps` o
descartados, es que Linux se retrasó más que el anillo; eso no pasaba en Vitis.

## Checklist

- [x] CMA liberada (~49 MB libres de 128).
- [x] u-dma-buf como submódulo en `Linux/udmabuf` (`v5.9.0`), para PetaLinux. En PYNQ no compila.
- [x] Headers de XRT y `uuid-dev` en la placa.
- [x] `load_overlay.sh`: el overlay se carga sin Jupyter (`overlay loaded`).
- [x] Etapa 1: `make` sin warnings, 8/8, `0x8C000800`, TID 1 TDEST 0 TUSER 0..7, gaps 0, **4106 µs**, 1 descartado.
- [x] Etapa 2: 4 × 2000/2000, 0 descartados, gaps 0, **81 932–81 948 µs**, 200 MB/s.
- [x] Exp. F: P = 6 y 5 PASS; P = 4 FAIL previsto (355 MB/s, ~11 % de muestras perdidas, 0 descartados).

### Resultado del experimento F

| Periodo | Tiempo (último canal) | Caudal | Resultado |
|---|---|---|---|
| 6 | 61 470 µs (rampas 61 440) | 267 MB/s | PASS |
| 5 | 51 228 µs (rampas 51 200) | 320 MB/s | PASS |
| 4 | 46 111 µs (rampas 40 960) | **355 MB/s** | FAIL: `gaps` 1970–1977, `overflow` 255, **0 `TUSER jumps`, 0 descartados** |

- Con P = 4, el caudal es el del S2MM (355 MB/s; 354 en el exp. D de Vitis). Las rampas pierden
  muestras **dentro** de los paquetes: última muestra 1 150 163 en vez de 1 023 999, o sea
  126 164 perdidas de 1 150 164 (**11,0 %**, ≈ 1 − 355/400). Los ~25 primeros paquetes salen limpios
  mientras se llena la FIFO de 2048.
- Las cuatro últimas muestras van de **144 en 144** (1 150 163 / 307 / 451 / 595), como en la celda
  7 del notebook: el último paquete de cada canal llega un turno del switch después.
- **0 descartados y 0 saltos de `TUSER`, incluso con un paquete cada ~5,8 µs**: el polling desde
  Linux sigue el ritmo del DMA. El límite es el hardware, no el programa.

