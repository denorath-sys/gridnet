/* SPDX-License-Identifier: GPL-3.0-only */
#include "spi.h"

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/init.h>

#define BUS 54000000u

void spi_speed(uint32_t spi, uint32_t hz, bool mode3)
{
	const uint32_t ctl = SPI_MASTER | SPI_CTL0_SWNSSEN | (mode3 ? SPI_CTL0_CKPL | SPI_CTL0_CKPH : 0);
	uint32_t psc = 0;

	while (psc < 7 && BUS >> (psc + 1) > hz) {
		psc++;
	}
	SPI_CTL0(spi) = ctl | CTL0_PSC(psc);
	SPI_CTL0(spi) = ctl | CTL0_PSC(psc) | SPI_CTL0_SPIEN;
}

void spi_bytes(uint32_t spi, const uint8_t *out, uint8_t *in, size_t len)
{
	while (len--) {
		uint8_t byte;

		SPI_DATA(spi) = out ? *out++ : 0xFF;
		while (!(SPI_STAT(spi) & SPI_STAT_RBNE)) {
		}
		byte = (uint8_t)SPI_DATA(spi);
		if (in) {
			*in++ = byte;
		}
	}
}

/* ------------------------------- for Zephyr ------------------------------- */

/* A list of buffers, and where in it we are. */
struct place {
	const struct spi_buf *buf;
	size_t left, at;
};

static struct place first(const struct spi_buf_set *set)
{
	return (struct place){set ? set->buffers : NULL, set ? set->count : 0, 0};
}

static bool any(struct place *p)
{
	while (p->left && p->at == p->buf->len) {
		p->buf++;
		p->left--;
		p->at = 0;
	}
	return p->left;
}

static uint8_t *next(struct place *p, size_t len)
{
	uint8_t *data = p->left && p->buf->buf ? (uint8_t *)p->buf->buf + p->at : NULL;

	p->at += p->left ? len : 0;
	return data;
}

/* All are selected by a low line, on port A. For its first clocks the card must not be. */
static void select(const struct spi_config *config, bool on)
{
	if (config->cs.gpio.port) {
		GPIO_BOP(GPIOA) = BIT(config->cs.gpio.pin) << (on && !(config->operation & SPI_CS_ACTIVE_HIGH) ? 16 : 0);
	}
}

/* Only one task uses it. */
static int on_transceive(const struct device *dev, const struct spi_config *config, const struct spi_buf_set *tx,
			 const struct spi_buf_set *rx)
{
	struct place out = first(tx), in = first(rx);

	ARG_UNUSED(dev);
	spi_speed(SPI0, config->frequency, false);
	select(config, true);
	for (;;) {
		const bool sends = any(&out), receives = any(&in);
		size_t len = sends ? out.buf->len - out.at : SIZE_MAX;

		if (!sends && !receives) {
			break;
		}
		len = receives ? MIN(len, in.buf->len - in.at) : len;

		const uint8_t *from = next(&out, len);

		spi_bytes(SPI0, from, next(&in, len), len);
	}
	if (!(config->operation & SPI_HOLD_ON_CS)) {
		select(config, false);
	}
	return 0;
}

static int on_release(const struct device *dev, const struct spi_config *config)
{
	ARG_UNUSED(dev);
	select(config, false);
	return 0;
}

static int on_init(const struct device *dev)
{
	const uint32_t chips = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2;

	ARG_UNUSED(dev);
	RCU_APB2EN |= RCU_APB2EN_PAEN | RCU_APB2EN_SPI0EN;
	GPIO_BOP(GPIOA) = chips; /* none, from the start */
	gpio_init(GPIOA, GPIO_MODE_OUT_PP, GPIO_OSPEED_50MHZ, chips);
	gpio_init(GPIOA, GPIO_MODE_AF_PP, GPIO_OSPEED_50MHZ, GPIO_PIN_5 | GPIO_PIN_7);
	return 0;
}

static DEVICE_API(spi, api) = {.transceive = on_transceive, .release = on_release};

DEVICE_DT_DEFINE(DT_NODELABEL(spi0), on_init, NULL, NULL, NULL, POST_KERNEL, CONFIG_SPI_INIT_PRIORITY, &api);

/* An SD card starts with 400 kHz at most, and SPI0 divides its bus's clock by no more than
 * 256: from 108 MHz that is too fast. Before the UARTs reckon with that clock. */
static int slow_bus(void)
{
	RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_APB2PSC) | RCU_APB2_CKAHB_DIV2;
	return 0;
}
SYS_INIT(slow_bus, PRE_KERNEL_1, 0);
