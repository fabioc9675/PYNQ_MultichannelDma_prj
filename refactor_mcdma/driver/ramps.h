/*
 * ramps.h - Driver of the 8 PL ramps (axis_ramp) through their two AXI GPIO.
 *
 *   ramp_gpio ch1 (out)  ctrl of the 8 ramps: [7:0] enables, [31:16] period
 *   ramp_gpio ch2 (in)   overflow counters of ramps 1..4 (8 bits each)
 *   ovf_gpio  ch1 (in)   overflow counters of ramps 5..8
 *
 * Each ramp word: TDATA = channel [31:28] & sample [27:0].
 */
#ifndef RAMPS_H
#define RAMPS_H

#include <stdint.h>
#include "regs.h"

#define RAMPS_NUM 8
#define RAMP_PKT_WORDS 512 /* generic PKT_WORDS of axis_ramp */

#define RAMP_CHANNEL(w) ((uint32_t)(w) >> 28)
#define RAMP_SAMPLE(w) ((uint32_t)(w) & 0x0FFFFFFFu)

typedef struct
{
    regs_t ctrl_gpio; /* ramp_gpio */
    regs_t ovf_gpio;  /* ovf_gpio */
} ramps_t;

/* enables: bit (ch - 1) = ramp ch on; period: clock cycles (10 ns) per sample.
   A ramp starts from sample 0 when enabled and ends its packet when disabled. */
void ramps_set(const ramps_t *r, uint32_t enables, uint32_t period);
unsigned ramps_overflow(const ramps_t *r, int ch); /* samples lost by ramp ch (saturates at 255) */

#endif
