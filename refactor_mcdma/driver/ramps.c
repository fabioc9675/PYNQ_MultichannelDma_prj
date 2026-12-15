/*
 * ramps.c - Driver of the 8 PL ramps. See ramps.h.
 */
#include "ramps.h"

#define GPIO_DATA 0x00  /* channel 1 */
#define GPIO2_DATA 0x08 /* channel 2 */

void ramps_set(const ramps_t *r, uint32_t enables, uint32_t period)
{
    reg_write(r->ctrl_gpio, GPIO_DATA, ((period & 0xFFFFu) << 16) | (enables & 0xFFu));
}

unsigned ramps_overflow(const ramps_t *r, int ch)
{
    uint32_t v = ch <= 4 ? reg_read(r->ctrl_gpio, GPIO2_DATA) : reg_read(r->ovf_gpio, GPIO_DATA);

    return (v >> (8 * ((ch - 1) % 4))) & 0xFF;
}
