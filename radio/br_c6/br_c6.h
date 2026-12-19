/*
 * br_ll's radio on the ESP32-C6: the BLE scheduler's items, its link layer's clock and a timer on it,
 * see DESIGN.md, "Basic Rate on the ESP32-C6's scheduler", and radio/esp32c6/hw/btsched.md.
 *
 * The engine asks for TX and RX at microseconds of the clock, on the 1 MHz grid, with the 32 low bits of a sync
 * word as the access address; each becomes an item, handed to the scheduler when the one before has ended,
 * a TX and the RX after it as one chain; what comes back goes to the engine.
 */
#ifndef BR_C6_H
#define BR_C6_H

#include <stdint.h>

#include "br_engine.h"

struct br_c6_stats {
    uint32_t tx, rx, sync; /* items ended, and RXs that caught a packet */
    uint32_t late, busy;   /* items given up as handed over too late, and asked for with none free */
};

/* The radio up, its clock running; off. */
void br_c6_up(void);
void br_c6_off(void);
/* The radio's, the clock's and the timer's entries of ops. */
void br_c6_platform(br_platform_ops_t *ops);
/* The engine the radio's ends go to, once br_engine_init has made it. */
void br_c6_attach(br_engine_t *engine);
/* The main loop's turn: the running item collected if it has ended, the next handed over, a timer due fired. */
void br_c6_service(void);
void br_c6_stats(struct br_c6_stats *out);

#endif
