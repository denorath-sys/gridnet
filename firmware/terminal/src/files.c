/* SPDX-License-Identifier: GPL-3.0-only */
#include "files.h"

#include <string.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/fs/fs.h>

#include "../../src/files/card_apps.h"
#include "../../src/forth/forth.h"
#include "spi.h"

/* Only one task uses them, and they are too large for its stack. */
static struct fs_file_t file;
static struct fs_dir_t dir;
static struct fs_dirent entry;

FS_FSTAB_DECLARE_ENTRY(DT_NODELABEL(lfs1));
static struct fs_mount_t *const chip = &FS_FSTAB_ENTRY(DT_NODELABEL(lfs1));

/* ----------------------------------- card --------------------------------- */

#define CARD_CS BIT(2) /* on port A */

static bool card_is_fast;

static void on_card_speed(void *ctx, bool fast)
{
	ARG_UNUSED(ctx);
	card_is_fast = fast;
	spi_speed(SPI0, fast ? 24000000 : 400000, false);
}

static void on_card_select(void *ctx, bool on)
{
	still_alive();
	if (on) {
		on_card_speed(ctx, card_is_fast); /* the chips have their own */
	}
	GPIO_BOP(GPIOA) = on ? CARD_CS << 16 : CARD_CS;
}

static uint8_t on_card_exchange(void *ctx, uint8_t out)
{
	ARG_UNUSED(ctx);
	spi_bytes(SPI0, &out, &out, 1);
	return out;
}

static void on_card_wait(void *ctx)
{
	ARG_UNUSED(ctx);
	k_msleep(1);
}

static struct gn_card_apps card = {.host = {NULL, on_card_speed, on_card_select, on_card_exchange, on_card_wait}};

static bool on_card(const char *path)
{
	return path[1] == 'S';
}

bool files_card(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	return !on || gn_card_apps_begin(&card);
}

/* ---------------------------------- files --------------------------------- */

static int32_t on_size(void *ctx, const char *path)
{
	int e;

	ARG_UNUSED(ctx);
	if (on_card(path)) {
		return gn_card_apps_size(&card, path);
	}
	still_alive();
	e = fs_stat(path, &entry);
	return !e ? (int32_t)entry.size : e == -ENOENT ? -1 : -2;
}

static bool on_read(void *ctx, const char *path, uint32_t at, uint8_t *data, size_t len)
{
	ssize_t n;

	ARG_UNUSED(ctx);
	if (on_card(path)) {
		return gn_card_apps_read(&card, path, at, data, len);
	}
	fs_file_t_init(&file);
	still_alive();
	if (fs_open(&file, path, FS_O_READ)) {
		return false;
	}
	n = fs_seek(&file, at, FS_SEEK_SET);
	n = n ? n : fs_read(&file, data, len);
	return !fs_close(&file) && n == (ssize_t)len;
}

static bool on_write(void *ctx, const char *path, uint32_t at, const uint8_t *data, size_t len)
{
	int e;

	ARG_UNUSED(ctx);
	still_alive();
	fs_file_t_init(&file);
	e = fs_open(&file, path, FS_O_CREATE | FS_O_RDWR);
	if (e == -ENOENT) {
		/* Its directories are missing. The first is where the chip is mounted. */
		char part[32];

		for (size_t i = sizeof("/lfs/") - 1; path[i] && i < sizeof(part); i++) {
			if (path[i] == '/') {
				memcpy(part, path, i);
				part[i] = 0;
				fs_mkdir(part);
			}
		}
		fs_file_t_init(&file);
		e = fs_open(&file, path, FS_O_CREATE | FS_O_RDWR);
	}
	if (e) {
		return false;
	}
	e = fs_seek(&file, at, FS_SEEK_SET);
	e = e ? e : fs_write(&file, data, len);
	return !fs_close(&file) && e == (int)len;
}

static bool on_remove(void *ctx, const char *path)
{
	int e;

	ARG_UNUSED(ctx);
	still_alive();
	e = fs_unlink(path);
	return !e || e == -ENOENT;
}

static bool each_entry(const char *path, void (*each)(void *to, const char *name), void *to)
{
	int e;

	still_alive();
	fs_dir_t_init(&dir);
	e = fs_opendir(&dir, path);
	if (e) {
		return e == -ENOENT;
	}
	while (!(e = fs_readdir(&dir, &entry)) && entry.name[0]) {
		if (entry.type == FS_DIR_ENTRY_FILE) {
			each(to, entry.name);
		}
	}
	return !fs_closedir(&dir) && !e;
}

static bool on_list(void *ctx, const char *path, void (*each)(void *to, const char *name), void *to)
{
	ARG_UNUSED(ctx);
	return on_card(path) ? gn_card_apps_list(&card, each, to) : each_entry(path, each, to);
}

static void one_more(void *to, const char *name)
{
	ARG_UNUSED(name);
	++*(int32_t *)to;
}

static int32_t on_count(void *ctx, const char *path)
{
	int32_t n = 0;

	ARG_UNUSED(ctx);
	return each_entry(path, one_more, &n) ? n : -2;
}

static bool on_rename(void *ctx, const char *from, const char *to)
{
	ARG_UNUSED(ctx);
	still_alive();
	return !fs_rename(from, to);
}

const struct gn_fs files = {NULL, on_size, on_read, on_write, on_remove, on_count, on_list, on_rename};

/* ---------------------------------- chips --------------------------------- */

#define FLASH DEVICE_DT_GET(DT_NODELABEL(flash))
#define FIRST_BLOCKS 8192 /* where LittleFS begins */

static uint8_t ask_flash(uint8_t command)
{
	static const struct spi_dt_spec spi = SPI_DT_SPEC_GET(DT_NODELABEL(flash), SPI_WORD_SET(8) | SPI_TRANSFER_MSB, 0);
	uint8_t data[2] = {command, 0};
	const struct spi_buf buf = {data, sizeof(data)};
	const struct spi_buf_set both = {&buf, 1};

	return spi_transceive_dt(&spi, &both, &both) ? 0xFF : data[1];
}

/* It may still be erasing, if only the processor has been restarted. */
static bool is_there(void)
{
	for (int i = 0; ask_flash(0x05) & 1; i++) {
		if (i == 100) {
			return false;
		}
		k_msleep(10);
	}
	return ask_flash(0x9F) == 0xEF && (device_is_ready(FLASH) || !device_init(FLASH));
}

static bool is_empty(void)
{
	for (uint32_t at = 0; at < FIRST_BLOCKS; at += 32) {
		uint32_t word[8];

		if (flash_read(FLASH, at, word, sizeof(word))) {
			return false;
		}
		for (unsigned i = 0; i < 8; i++) {
			if (word[i] != UINT32_MAX) {
				return false;
			}
		}
	}
	return true;
}

/* Zephyr would format whatever it cannot read, also after a bad contact. */
bool files_mount(void *ctx, bool erase)
{
	bool ok;

	ARG_UNUSED(ctx);
	if (!is_there()) {
		return false;
	}
	fs_unmount(chip); /* if it is, but something on it could not be read */
	if (erase) {
		if (flash_erase(FLASH, 0, FIRST_BLOCKS)) {
			return false;
		}
	} else if (!fs_mount(chip)) {
		return true;
	}
	if (!is_empty()) {
		return false;
	}
	chip->flags &= ~FS_MOUNT_FLAG_NO_FORMAT;
	ok = !fs_mount(chip);
	chip->flags |= FS_MOUNT_FLAG_NO_FORMAT;
	return ok;
}

/* The 23LC1024. */
static bool ram_transfer(uint8_t command, uint32_t addr, uint8_t *data)
{
	static const struct spi_dt_spec ram =
		SPI_DT_SPEC_GET(DT_NODELABEL(sram), SPI_WORD_SET(8) | SPI_TRANSFER_MSB, 0);
	uint8_t head[4] = {command, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr};
	const struct spi_buf out[2] = {{head, 4}, {data, GN_FORTH_LINE}}, in[2] = {{NULL, 4}, {data, GN_FORTH_LINE}};
	const struct spi_buf_set tx = {out, command == 2 ? 2 : 1}, rx = {in, 2};

	return !(command == 2 ? spi_write_dt(&ram, &tx) : spi_transceive_dt(&ram, &tx, &rx));
}

bool files_ram_read(void *ctx, uint32_t addr, uint8_t *data)
{
	ARG_UNUSED(ctx);
	return ram_transfer(3, addr, data);
}

bool files_ram_write(void *ctx, uint32_t addr, const uint8_t *data)
{
	ARG_UNUSED(ctx);
	return ram_transfer(2, addr, (uint8_t *)data);
}
