/* SPDX-License-Identifier: GPL-3.0-only */
/* TIMER5 tells the converter at PA4 when to take the next of 32 samples, which DMA brings
 * from RAM, round and round. After each round an interrupt makes the samples a little smaller. */
#include "sound.h"

#include <gd32vf103.h>
#include <zephyr/kernel.h>

#define AMPLIFIER BIT(8) /* PA8: low switches it off */
#define SAMPLES 32
#define TIMER_CLOCK 108000000
#define MIDDLE 2048
#define RISE 4 /* rounds */

/* Silence first: C31 has to charge before the amplifier is on, or it would click, and then
 * the amplifier has to start. */
static const struct note {
	uint16_t hz, rounds; /* of 32 samples */
	bool on, heard;
} notes[] = {
	{1000, 70, false, false},
	{1000, 60, true, false},
	{988, 120, true, true},
	{1319, 400, true, true},
	{1000, 5, true, false},
};

static uint16_t samples[SAMPLES];
static const uint16_t highs[] = {200, 600, 1800}; /* 10 dB each */
static uint16_t highest, played;
static uint8_t note;
static volatile bool rings;

/* `high` is at most 1800, as the converter reaches neither ground nor its supply. */
static void shape(uint32_t high)
{
	static const uint8_t sine[] = {0, 25, 50, 71, 90, 106, 118, 126, 128};

	for (unsigned i = 0; i < SAMPLES / 2; i++) {
		const uint32_t v = high * sine[i <= 8 ? i : 16 - i] / 128;

		samples[i] = (uint16_t)(MIDDLE + v);
		samples[i + SAMPLES / 2] = (uint16_t)(MIDDLE - v);
	}
}

static void amplifier(bool on)
{
	GPIO_BOP(GPIOA) = on ? AMPLIFIER : AMPLIFIER << 16;
}

static void begin_note(void)
{
	TIMER_CAR(TIMER5) = TIMER_CLOCK / SAMPLES / notes[note].hz - 1;
	amplifier(notes[note].on);
	played = 0;
}

static void end(void)
{
	amplifier(false);
	TIMER_CTL0(TIMER5) = 0;
	DMA_CH2CTL(DMA1) = 0;
	DAC_CTL = 0;
	RCU_APB1EN &= ~(RCU_APB1EN_TIMER5EN | RCU_APB1EN_DACEN);
	RCU_AHBEN &= ~RCU_AHBEN_DMA1EN;
	rings = false;
}

static void on_round(const void *arg)
{
	const struct note *n;
	uint32_t high = 0;

	ARG_UNUSED(arg);
	DMA_INTC(DMA1) = DMA_INTC_GIFC << (2 * 4);
	if (++played == notes[note].rounds) {
		if (++note == ARRAY_SIZE(notes)) {
			end();
			return;
		}
		begin_note();
	}
	n = &notes[note];
	if (n->heard) {
		const uint32_t left = n->rounds - played;

		high = (uint32_t)highest * left / n->rounds * left / n->rounds;
		high = played < RISE ? high * played / RISE : high;
	}
	shape(high);
}

void sound_begin(void)
{
	amplifier(false);
	gpio_init(GPIOA, GPIO_MODE_OUT_PP, GPIO_OSPEED_2MHZ, AMPLIFIER);
	gpio_init(GPIOA, GPIO_MODE_AIN, GPIO_OSPEED_2MHZ, BIT(4));
	IRQ_CONNECT(DMA1_Channel2_IRQn, 0, on_round, NULL, 0);
	irq_enable(DMA1_Channel2_IRQn);
}

bool sound_rings(void)
{
	return rings;
}

void sound_ring(unsigned loudness)
{
	if (rings) {
		return;
	}
	rings = true;
	highest = highs[loudness - 1];
	note = 0;
	shape(0);
	RCU_APB1EN |= RCU_APB1EN_TIMER5EN | RCU_APB1EN_DACEN;
	RCU_AHBEN |= RCU_AHBEN_DMA1EN;
	begin_note();

	DMA_CH2PADDR(DMA1) = (uint32_t)&DAC0_R12DH;
	DMA_CH2MADDR(DMA1) = (uint32_t)samples;
	DMA_CH2CNT(DMA1) = SAMPLES;
	/* To the peripheral 32 bits, as it wants them; from memory 16. */
	DMA_CH2CTL(DMA1) = DMA_CHXCTL_DIR | DMA_CHXCTL_CMEN | DMA_CHXCTL_MNAGA | CHCTL_PWIDTH(2) | CHCTL_MWIDTH(1) |
			   DMA_CHXCTL_FTFIE | DMA_CHXCTL_CHEN;
	DAC0_R12DH = MIDDLE;
	DAC_CTL = DAC_CTL_DEN0 | DAC_CTL_DTEN0 | DAC_CTL_DDMAEN0; /* its trigger 0 is TIMER5 */
	TIMER_CTL1(TIMER5) = 2 << 4; /* which tells it at each update */
	TIMER_CTL0(TIMER5) = TIMER_CTL0_CEN;
}
