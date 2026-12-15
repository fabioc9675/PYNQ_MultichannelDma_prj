/*
 * sim_platform.c - A PC model of the KR260 design, implementing the PLATFORM
 * layer (uio.h, dmamem.h). Linked instead of the files in platform/, it runs the same
 * driver and the same applications on a PC, without the board.
 *
 * Registers are plain memory; DMA memory is malloc'd and given a fake physical
 * address. A thread plays the 8 ramps + the S2MM side of the MCDMA:
 *   - a ramp runs while its enable bit is set (and ends one more packet when
 *     it is cleared); the period is ignored: the model runs as fast as it can;
 *   - each packet goes into the channel's current descriptor, followed by
 *     physical address (CURDESC, then nxtdesc), with Cmplt|SOF|EOF|length and
 *     the sideband; the channel goes idle after TAILDESC and goes on when
 *     TAILDESC moves; with no descriptor the packet is dropped (CPKTDROP);
 *   - every `coalesce` packets (CR[23:16]) the channel's interrupt is raised
 *     if CR.IOC is on; it stays pending until the program waits for it.
 * Not modelled: SR bits (write-1-to-clear), timing, ramp overflow, errors.
 *
 * Faults to test the checks (environment):
 *   SIM_LOSS=n     lose n samples before every 10th packet of every ramp
 *   SIM_CORRUPT=1  flip one bit of a word in the middle of ch3's packet 777
 */
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dmamem.h"
#include "mcdma.h"
#include "ramps.h"
#include "uio.h"

#define PHYS_BASE 0x3FA00000ull
#define NCH 8
#define FD_BASE 100 /* fake fd of s2mm_chN = FD_BASE + N */

static uint32_t regs_mcdma[16384], regs_ctrl[16384], regs_ovf[16384];
static uint8_t *mem_base;
static size_t mem_size;
static int irq_pending[NCH + 1], irq_enabled[NCH + 1];

static void *model(void *arg);

/* ---------------- uio.h ---------------- */

volatile void *uio_map(const char *name, size_t *size)
{
    static int started;

    *size = sizeof regs_mcdma;
    printf("%s: (model) %zu bytes of registers\n", name, *size);
    if (!started)
    {
        pthread_t t;

        setvbuf(stdout, NULL, _IONBF, 0);
        started = 1;
        pthread_create(&t, NULL, model, NULL);
    }
    if (strcmp(name, "mcdma") == 0)
        return regs_mcdma;
    if (strcmp(name, "ramp_gpio") == 0)
        return regs_ctrl;
    if (strcmp(name, "ovf_gpio") == 0)
        return regs_ovf;
    return NULL;
}

int uio_open(const char *name)
{
    int ch;

    if (sscanf(name, "s2mm_ch%d", &ch) == 1 && ch >= 1 && ch <= NCH)
        return FD_BASE + ch;
    fprintf(stderr, "no UIO device named %s (model)\n", name);
    return -1;
}

void uio_close(int fd) { (void)fd; }

void uio_irq_enable(int fd)
{
    __atomic_store_n(&irq_enabled[fd - FD_BASE], 1, __ATOMIC_SEQ_CST);
}

static double now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int uio_irq_wait_any(const int *fds, int n, int timeout_ms, int *ready)
{
    double t0 = now_ms();

    for (;;)
    {
        int count = 0;

        for (int i = 0; i < n; i++)
        {
            int ch = fds[i] - FD_BASE;

            ready[i] = 0;
            if (fds[i] < 0 || !__atomic_load_n(&irq_enabled[ch], __ATOMIC_SEQ_CST))
                continue;
            if (__atomic_exchange_n(&irq_pending[ch], 0, __ATOMIC_SEQ_CST))
            {
                irq_enabled[ch] = 0; /* like the kernel: off until uio_irq_enable() */
                ready[i] = 1;
                count++;
            }
        }
        if (count)
            return count;
        if (now_ms() - t0 > timeout_ms)
            return 0;
        sched_yield();
    }
}

/* ---------------- dmamem.h ---------------- */

int dmamem_open(dmamem_t *d, size_t size)
{
    mem_base = malloc(size);
    mem_size = size;
    if (mem_base == NULL)
        return -1;
    d->virt = mem_base;
    d->phys = PHYS_BASE;
    d->size = size;
    d->used = 0;
    printf("DMA memory (model): phys 0x%010llX, %zu bytes\n", (unsigned long long)d->phys, size);
    return 0;
}

void dmamem_close(dmamem_t *d) { (void)d; }

volatile void *dmamem_alloc(dmamem_t *d, size_t bytes, size_t align, uint64_t *phys)
{
    size_t off = (d->used + align - 1) & ~(align - 1);

    if (off + bytes > d->size)
    {
        fprintf(stderr, "dmamem_alloc: %zu bytes do not fit\n", bytes);
        return NULL;
    }
    d->used = off + bytes;
    *phys = d->phys + off;
    return d->virt + off;
}

/* ---------------- the model ---------------- */

static void *virt_of(uint64_t phys)
{
    if (phys < PHYS_BASE || phys >= PHYS_BASE + mem_size)
    {
        fprintf(stderr, "MODEL: the DMA was given address 0x%llx, outside the DMA memory\n",
                (unsigned long long)phys);
        exit(3);
    }
    return mem_base + (phys - PHYS_BASE);
}

#define R(off) (*(volatile uint32_t *)&regs_mcdma[(off) / 4])

static uint64_t reg64(uint32_t lo_off)
{
    return ((uint64_t)R(lo_off + 4) << 32) | R(lo_off);
}

static uint64_t next_of(uint64_t bd_phys)
{
    volatile mcdma_bd_t *bd = virt_of(bd_phys);

    return ((uint64_t)bd->nxtdesc_msb << 32) | bd->nxtdesc;
}

static void *model(void *arg)
{
    uint64_t cur[NCH + 1] = {0}, idle_tail[NCH + 1] = {0};
    int idle[NCH + 1] = {0}, started[NCH + 1] = {0}, one_more[NCH + 1] = {0}, was_on[NCH + 1] = {0};
    uint32_t sample[NCH + 1] = {0}, tuser[NCH + 1] = {0}, pkt[NCH + 1] = {0}, since_irq[NCH + 1] = {0};
    int loss = getenv("SIM_LOSS") ? atoi(getenv("SIM_LOSS")) : 0;
    int corrupt = getenv("SIM_CORRUPT") != NULL;

    (void)arg;
    for (;;)
    {
        uint32_t ctrl = *(volatile uint32_t *)&regs_ctrl[0];

        if (R(S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RESET)
        { /* reset: values seen on the board */
            R(S2MM_REG(MCDMA_CCR)) = 0x00010100;
            R(S2MM_REG(MCDMA_CHEN)) = 1;
            continue;
        }
        for (int ch = 1; ch <= NCH; ch++)
        {
            int on = (ctrl >> (ch - 1)) & 1;
            uint64_t tail;
            volatile mcdma_bd_t *bd;
            volatile uint32_t *w;

            if (on)
                was_on[ch] = 1;
            else if (was_on[ch])
            { /* just stopped: the ramp ends one more packet */
                was_on[ch] = 0;
                one_more[ch] = 1;
            }
            if (!on && !one_more[ch])
                continue;
            if (!on)
                one_more[ch] = 0;
            if (!started[ch])
            { /* the channel starts at CURDESC once enabled and running */
                if (!((R(S2MM_REG(MCDMA_CHEN)) >> (ch - 1)) & 1) || !(R(S2MM_REG(MCDMA_CCR)) & MCDMA_CCR_RS))
                    continue;
                cur[ch] = reg64(S2MM_CH_REG(ch, MCDMA_CURDESC));
                started[ch] = 1;
            }
            tail = reg64(S2MM_CH_REG(ch, MCDMA_TAILDESC));
            if (idle[ch] && tail != idle_tail[ch])
            { /* TAILDESC moved: go on from the descriptor after the old tail */
                idle[ch] = 0;
                cur[ch] = next_of(cur[ch]);
            }
            if (pkt[ch] % 10 == 9)
                sample[ch] += loss;
            bd = virt_of(cur[ch]);
            if (idle[ch] || (bd->status & BD_STS_CMPLT))
            { /* no descriptor: the packet is dropped */
                R(S2MM_REG(MCDMA_CPKTDROP))++;
                sample[ch] += RAMP_PKT_WORDS;
                tuser[ch]++;
                pkt[ch]++;
                continue;
            }
            w = virt_of(((uint64_t)bd->buffer_address_msb << 32) | bd->buffer_address);
            for (int k = 0; k < RAMP_PKT_WORDS; k++)
                w[k] = ((uint32_t)ch << 28) | ((sample[ch] + k) & 0x0FFFFFFF);
            if (corrupt && ch == 3 && pkt[ch] == 777)
                w[300] ^= 0x40;
            sample[ch] += RAMP_PKT_WORDS;
            bd->sideband = ((uint32_t)ch << 24) | ((uint32_t)(ch - 1) << 16) | (tuser[ch]++ & 0xFFFF);
            __sync_synchronize();
            bd->status = BD_STS_CMPLT | BD_STS_SOF | BD_STS_EOF | (RAMP_PKT_WORDS * 4);
            pkt[ch]++;
            if (cur[ch] == tail)
            { /* that was TAILDESC: idle until it moves */
                idle[ch] = 1;
                idle_tail[ch] = tail;
            }
            else
                cur[ch] = next_of(cur[ch]);
            {
                uint32_t cr = R(S2MM_CH_REG(ch, MCDMA_CR));
                uint32_t coalesce = (cr >> 16) & 0xFF;

                if (++since_irq[ch] >= (coalesce ? coalesce : 1))
                {
                    since_irq[ch] = 0;
                    if (cr & MCDMA_CR_IOC_IRQ)
                        __atomic_store_n(&irq_pending[ch], 1, __ATOMIC_SEQ_CST);
                }
            }
        }
        sched_yield();
    }
    return NULL;
}
