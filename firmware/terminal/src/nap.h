/* SPDX-License-Identifier: GPL-3.0-only */
/* Waiting with a slow clock. At 108 MHz the processor takes some 11 mA even while it does
 * nothing (data sheet, table 4-7); from its crystal alone, without the PLL, a fraction of that. */
#ifndef GRIDNET_NAP_H
#define GRIDNET_NAP_H

#include <zephyr/kernel.h>

/* Milliseconds since the start. Not k_uptime_get(): Zephyr's clock slows down with the
 * processor's, and only here is it known by how much. */
int64_t now(void);
/* Until `woken` is given and the UARTs are quiet again, or `ms` are over. They receive
 * meanwhile. Nothing else may be going on: SPI and ADC would get another clock, too. */
void nap(struct k_sem *woken, unsigned ms);

#endif
