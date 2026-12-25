/* SPDX-License-Identifier: GPL-3.0-only */
#include "nap.h"

#include <gd32vf103.h>

/* Zephyr counts a quarter of the processor's clock: 108 MHz, or in a nap 8. */
#define FAST_MS 27000
#define SLOW_MS 2000
#define QUIET (2 * SLOW_MS)    /* as long as 23 bytes: whoever was sending is done */
#define LONGEST (40 * SLOW_MS) /* nearly as much as the queue holds */
#define SLOW_BAUD ((8000000 + 115200 / 2) / 115200)

static int64_t missed; /* by Zephyr's clock, in its own units */
static uint32_t baud0, baud2, buses;

#define BUSES (RCU_CFG0_APB1PSC | RCU_CFG0_APB2PSC)

int64_t now(void)
{
	return ((int64_t)k_cycle_get_64() + missed) / FAST_MS;
}

static void source(uint32_t which, uint32_t is)
{
	RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_SCS) | which;
	while ((RCU_CFG0 & RCU_CFG0_SCSS) != is) {
	}
}

static void slow(void)
{
	source(RCU_CKSYSSRC_HXTAL, RCU_SCSS_HXTAL);
	RCU_CTL &= ~(RCU_CTL_PLLEN | RCU_CTL_PLL1EN | RCU_CTL_PLL2EN); /* the last two serve nothing anyway */
	buses = RCU_CFG0 & BUSES;
	RCU_CFG0 &= ~BUSES; /* not divided */
	baud0 = USART_BAUD(USART0);
	baud2 = USART_BAUD(USART2);
	USART_BAUD(USART0) = SLOW_BAUD;
	USART_BAUD(USART2) = SLOW_BAUD;
}

static void fast(void)
{
	RCU_CTL |= RCU_CTL_PLLEN;
	while (!(RCU_CTL & RCU_CTL_PLLSTB)) {
	}
	RCU_CFG0 |= buses; /* first, as they would not bear 108 MHz */
	source(RCU_CKSYSSRC_PLL, RCU_SCSS_PLL);
	USART_BAUD(USART0) = baud0;
	USART_BAUD(USART2) = baud2;
}

/* A byte that arrives while the clock changes is damaged. */
static void until_quiet(struct k_sem *woken)
{
	const uint32_t from = k_cycle_get_32();
	uint32_t last = from;

	while (k_cycle_get_32() - last < QUIET && k_cycle_get_32() - from < LONGEST) {
		if (!k_sem_take(woken, K_NO_WAIT)) {
			last = k_cycle_get_32();
		}
	}
}

void nap(struct k_sem *woken, unsigned ms)
{
	unsigned key;
	uint64_t from;

	while (!(USART_STAT(USART0) & USART_STAT_TC) || !(USART_STAT(USART2) & USART_STAT_TC)) {
	}
	key = irq_lock();
	if (k_sem_count_get(woken)) {
		irq_unlock(key);
		return;
	}
	slow();
	from = k_cycle_get_64();
	irq_unlock(key);

	if (!k_sem_take(woken, K_CYC(ms * SLOW_MS))) {
		until_quiet(woken);
	}

	key = irq_lock();
	missed += (int64_t)(k_cycle_get_64() - from) * (FAST_MS - SLOW_MS) / SLOW_MS;
	fast();
	irq_unlock(key);
}
