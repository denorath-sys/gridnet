/* SPDX-License-Identifier: GPL-3.0-only */
/* The keyboard's CH32V203K8T6. The wiring is in docs/keyboard.md. It uses no interrupts: it
 * looks at the keys every ms, and stops its clock as long as none is down. */
#include "scan.h"

#define REGISTER(address) (*(volatile uint32_t *)(address))

#define PWR_CTLR REGISTER(0x40007000)
#define IWDG_CTLR REGISTER(0x40003000)
#define IWDG_PSCR REGISTER(0x40003004)
#define IWDG_RLDR REGISTER(0x40003008)
#define AFIO_PCFR1 REGISTER(0x40010004)
#define EXTI_EVENR REGISTER(0x40010404)
#define EXTI_FTENR REGISTER(0x4001040C)
#define USART1_STATR REGISTER(0x40013800)
#define USART1_DATAR REGISTER(0x40013804)
#define USART1_BRR REGISTER(0x40013808)
#define USART1_CTLR1 REGISTER(0x4001380C)
#define RCC_APB2PCENR REGISTER(0x40021018)
#define RCC_APB1PCENR REGISTER(0x4002101C)
#define PFIC_SCTLR REGISTER(0xE000ED10)
#define STK_CTLR REGISTER(0xE000F000)
#define STK_CNT REGISTER(0xE000F008)

#define PA 0x40010800
#define PB 0x40010C00
#define CFGLR(port) REGISTER((port) + 0x00)
#define CFGHR(port) REGISTER((port) + 0x04)
#define INDR(port) REGISTER((port) + 0x08)
#define OUTDR(port) REGISTER((port) + 0x0C)
#define BSHR(port) REGISTER((port) + 0x10)
#define BCR(port) REGISTER((port) + 0x14)

/* The internal oscillator, which also runs after a reset and after Stop. */
#define PER_US 8u
#define PER_MS 8000u

/* PFIC_SCTLR */
enum { DEEP = 1 << 2, WFI_IS_WFE = 1 << 3, SET_EVENT = 1 << 5 };
/* USART1_STATR */
enum { SENT = 1 << 6, CAN_TAKE = 1 << 7 };

#define COLUMNS_B 0xFBu /* PB0, PB1, PB3 to PB7 */
#define COLUMNS_A 0x100u /* PA8 */

static const struct {
	uint32_t port, pin;
} columns[8] = {{PB, 1 << 0}, {PB, 1 << 1}, {PB, 1 << 3}, {PB, 1 << 4}, {PB, 1 << 5}, {PB, 1 << 6}, {PB, 1 << 7}, {PA, 1 << 8}};

static void wait(uint32_t us)
{
	const uint32_t start = STK_CNT;

	while (STK_CNT - start < us * PER_US) {
	}
}

static void feed(void)
{
	IWDG_CTLR = 0xAAAA;
}

static void setup(void)
{
	/* 4 s, or 2.7 to 5.4 as its oscillator is not exact. It goes on in Stop, so the chip starts anew
	 * now and then while nobody types. That takes no time and nobody notices. */
	IWDG_CTLR = 0x5555;
	IWDG_PSCR = 4; /* 40 kHz / 64 */
	IWDG_RLDR = 2500;
	IWDG_CTLR = 0xCCCC;
	feed();

	STK_CTLR = 1 | 1 << 2; /* on, at the speed of the processor */
	RCC_APB2PCENR = 1 << 0 | 1 << 2 | 1 << 3 | 1 << 14; /* AFIO, both ports, USART1 */
	RCC_APB1PCENR = 1 << 28; /* PWR */
	AFIO_PCFR1 = 2 << 24; /* debugging needs only two pins */

	/* 8 is an input with a pull resistor to what OUTDR says, 6 an open output, A the UART. PA13 and PA14 stay
	 * as they are, for debugging. The free pins get a pull resistor. */
	OUTDR(PA) = (OUTDR(PA) & 0x6000) | 0x9DFF;
	OUTDR(PB) = 0x00FF;
	CFGLR(PA) = 0x88888888;
	CFGHR(PA) = (CFGHR(PA) & 0x0FF00000) | 0x800888A6;
	CFGLR(PB) = 0x66666866;
	CFGHR(PB) = 0x88888888;

	/* Each row has an event of its own when it goes low; port A is what they start with. */
	EXTI_FTENR = 0xFF;
	EXTI_EVENR = 0xFF;

	USART1_BRR = 69; /* 115942 baud, 0.6% too fast */
	USART1_CTLR1 = 1 << 13 | 1 << 3;
}

static void look(uint8_t closed[8])
{
	for (unsigned row = 0; row < 8; row++) {
		closed[row] = 0;
	}
	for (unsigned column = 0; column < 8; column++) {
		BCR(columns[column].port) = columns[column].pin;
		wait(5);

		const uint32_t rows = ~INDR(PA);

		BSHR(columns[column].port) = columns[column].pin;
		for (unsigned row = 0; row < 8; row++) {
			closed[row] |= (uint8_t)((rows >> row & 1) << column);
		}
		wait(20); /* the pull-ups are weak: 50 kOhm and 100 pF take 5 us */
	}
}

static void wait_for_event(void)
{
	__asm__ volatile("wfi");
}

/* Until a key goes down, or the watchdog bites. */
static void stop(void)
{
	/* Forget the events of looking at the keys. */
	PFIC_SCTLR = WFI_IS_WFE | SET_EVENT;
	PFIC_SCTLR = WFI_IS_WFE;
	wait_for_event();

	/* A key that is down already pulls its row low now, which is an event as well. So none can
	 * be missed, whenever it goes down. */
	BCR(PB) = COLUMNS_B;
	BCR(PA) = COLUMNS_A;
	feed();
	PWR_CTLR = 1; /* Stop, with the regulator saving power */
	PFIC_SCTLR = WFI_IS_WFE | DEEP;
	wait_for_event();
	PFIC_SCTLR = WFI_IS_WFE;
	BSHR(PB) = COLUMNS_B;
	BSHR(PA) = COLUMNS_A;
	wait(20);
}

int main(void)
{
	static struct gn_scan scan;
	uint32_t last;

	setup();
	gn_scan_init(&scan);
	wait(20);
	last = STK_CNT;
	for (;;) {
		uint8_t closed[8];

		feed();
		look(closed);
		gn_scan_tick(&scan, closed);
		while (STK_CNT - last < PER_MS) {
			if (USART1_STATR & CAN_TAKE) {
				const int byte = gn_scan_next(&scan);

				if (byte >= 0) {
					USART1_DATAR = (uint32_t)byte;
				}
			}
		}
		last += PER_MS;
		if (gn_scan_is_idle(&scan) && USART1_STATR & SENT) {
			stop();
			last = STK_CNT;
		}
	}
}
