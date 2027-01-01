/* SPDX-License-Identifier: GPL-3.0-only */
/* Not the firmware: only its parts linked together, to be measured. */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/dac.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/fs/fs.h>
#include <zephyr/sys/ring_buffer.h>
#ifdef CONFIG_FAT_FILESYSTEM_ELM
#include <ff.h>
#endif
#define D(l) DEVICE_DT_GET(DT_NODELABEL(l))
RING_BUF_DECLARE(esp_rx, 256);
RING_BUF_DECLARE(kbd_rx, 32);
static void isr(const struct device *d, void *u)
{
	uint8_t c;
	uart_irq_update(d);
	while (uart_irq_rx_ready(d) && uart_fifo_read(d, &c, 1) == 1) ring_buf_put(u, &c, 1);
}
static const struct spi_dt_spec lcd = SPI_DT_SPEC_GET(DT_NODELABEL(ra8875), SPI_WORD_SET(8) | SPI_TRANSFER_MSB, 0);
static void lcd_write(const uint8_t *p, size_t n)
{
	struct spi_buf b = { (void *)p, n };
	struct spi_buf_set s = { &b, 1 };
	spi_write_dt(&lcd, &s);
}
#ifdef CONFIG_FILE_SYSTEM
static void files(const char *path, uint8_t *buf, size_t n)
{
	static struct fs_file_t f;
	static struct fs_dir_t d;
	static struct fs_dirent e;
	fs_mkdir(path);
	fs_file_t_init(&f);
	fs_open(&f, path, FS_O_CREATE | FS_O_RDWR);
	fs_seek(&f, 0, FS_SEEK_END);
	fs_write(&f, buf, n);
	fs_read(&f, buf, n);
	fs_truncate(&f, 0);
	fs_close(&f);
	fs_rename(path, path + 1);
	fs_dir_t_init(&d);
	fs_opendir(&d, path);
	while (!fs_readdir(&d, &e) && e.name[0]) lcd_write(e.name, 1);
	fs_closedir(&d);
	fs_unlink(path);
}
#endif
#ifdef CONFIG_FAT_FILESYSTEM_ELM
static FATFS fat;
static struct fs_mount_t sd = { .type = FS_FATFS, .fs_data = &fat, .mnt_point = "/SD:" };
#endif
#if defined(WITH_FORTH) || defined(WITH_ARCHIVE)
#include "fs.h"
static struct fs_file_t app_file;
static struct fs_dirent app_entry;
static int32_t fsize(void *c, const char *p)
{
	int e = fs_stat(p, &app_entry);
	return e == -ENOENT ? -1 : e ? -2 : (int32_t)app_entry.size;
}
static bool fread_at(void *c, const char *p, uint32_t at, uint8_t *d, size_t n)
{
	fs_file_t_init(&app_file);
	if (fs_open(&app_file, p, FS_O_READ)) return false;
	bool ok = !fs_seek(&app_file, at, FS_SEEK_SET) && fs_read(&app_file, d, n) == (ssize_t)n;
	return !fs_close(&app_file) && ok;
}
static bool fwrite_at(void *c, const char *p, uint32_t at, const uint8_t *d, size_t n)
{
	char dir[32];
	for (size_t i = 5; p[i]; i++) if (p[i] == '/') { memcpy(dir, p, i); dir[i] = 0; fs_mkdir(dir); }
	fs_file_t_init(&app_file);
	if (fs_open(&app_file, p, FS_O_CREATE | FS_O_RDWR)) return false;
	bool ok = !fs_seek(&app_file, at, FS_SEEK_SET) && fs_write(&app_file, d, n) == (ssize_t)n;
	return !fs_close(&app_file) && ok;
}
static bool fremove(void *c, const char *p) { int e = fs_unlink(p); return !e || e == -ENOENT; }
static int32_t fcount(void *c, const char *p)
{
	static struct fs_dir_t d;
	int32_t n = 0;
	fs_dir_t_init(&d);
	int e = fs_opendir(&d, p);
	if (e) return e == -ENOENT ? 0 : -2;
	while (!(e = fs_readdir(&d, &app_entry)) && app_entry.name[0]) n++;
	return fs_closedir(&d) || e ? -2 : n;
}
static bool flist(void *c, const char *p, void (*each)(void *to, const char *name), void *to)
{
	static struct fs_dir_t d;
	fs_dir_t_init(&d);
	int e = fs_opendir(&d, p);
	if (e) return e == -ENOENT;
	while (!(e = fs_readdir(&d, &app_entry)) && app_entry.name[0]) if (app_entry.type == FS_DIR_ENTRY_FILE) each(to, app_entry.name);
	return !fs_closedir(&d) && !e;
}
static bool frename(void *c, const char *a, const char *b) { return !fs_rename(a, b); }
static const struct gn_fs flash_fs = { 0, fsize, fread_at, fwrite_at, fremove, fcount, flist, frename };
#endif
#ifdef WITH_CONSOLE
#include "screen.h"
static struct gn_screen scr;
static void w(void *c, const uint8_t *d, size_t n) { while (n--) uart_poll_out(D(usart0), *d++); }
#ifdef WITH_ARCHIVE
#include "post.h"
static struct gn_archive archive;
static struct gn_post post;
#ifdef WITH_UI
#include "ui.h"
static struct gn_ui interface;
static struct gn_contacts contacts;
static struct gn_apps apps;
#ifdef WITH_KEYBOARD
#include "keyboard.h"
K_MSGQ_DEFINE(typed, 4, 8, 4);
#endif
#ifdef WITH_DISPLAY
#include "display.h"
#define LCD(hz) { .bus = D(spi1), .config = { .frequency = hz, .slave = 0, \
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPOL | SPI_MODE_CPHA, .cs = lcd_cs } }
#define lcd_cs { .gpio = GPIO_DT_SPEC_GET(DT_NODELABEL(spi1), cs_gpios) }
static const struct spi_dt_spec lcd_slow = LCD(4000000), lcd_read = LCD(7000000), lcd_fast = LCD(14000000);
static struct gn_display display;
static void d_reset(void *c, bool on) { gpio_pin_configure(D(gpiob), 1, on ? GPIO_OUTPUT_LOW : GPIO_OUTPUT_HIGH); }
static void d_wait(void *c, unsigned ms) { k_msleep(ms); }
static void d_write(void *c, bool fast, const uint8_t *p, size_t n)
{
	struct spi_buf b = { (void *)p, n };
	struct spi_buf_set s = { &b, 1 };
	spi_write_dt(fast ? &lcd_fast : &lcd_slow, &s);
}
static uint8_t d_read(void *c, uint8_t first)
{
	uint8_t x[2] = { first, 0 };
	struct spi_buf b = { x, 2 };
	struct spi_buf_set s = { &b, 1 };
	return spi_transceive_dt(&lcd_read, &s, &s) ? 0xFF : x[1];
}
static const struct gn_display_host display_host = { 0, d_reset, d_wait, d_write, d_read };
static void draw(void *c, unsigned x, unsigned y, enum gn_look l, const uint8_t *t, size_t n) { gn_display_draw(&display, x, y, l, t, n); }
static void cursor(void *c, unsigned x, unsigned y) { gn_display_cursor(&display, x, y); }
static void light(void *c, bool day, unsigned l) { gn_display_light(&display, day, l); }
#else
static void draw(void *c, unsigned x, unsigned y, enum gn_look l, const uint8_t *t, size_t n) { lcd_write(t, n); }
static void cursor(void *c, unsigned x, unsigned y) { lcd_write((const uint8_t *)&x, 1); }
static void light(void *c, bool day, unsigned l) { lcd_write(&gn_ui_palette[day].back, l); }
#endif
static void ring(void *c, unsigned l) { lcd_write((const uint8_t *)&l, 1); }
static bool set_seconds(void *c, uint32_t t) { return t; }
#endif
static uint32_t seconds(void *c) { return k_uptime_get() / 1000; }
#ifdef WITH_UI
static bool installed(void *c, const struct gn_app_name *n) { return gn_apps_installed(&apps, n); }
static const struct gn_ui_host ui_host = { 0, draw, cursor, seconds, set_seconds, light, ring };
static void changed(void *c, uint8_t b) { gn_ui_changed(&interface); }
static void trouble(void *c, bool t) { gn_ui_trouble(&interface, t); }
#else
static bool installed(void *c, const struct gn_app_name *n) { return fcount(0, n->c) > 0; }
static void changed(void *c, uint8_t b) { lcd_write(&b, 1); }
static void trouble(void *c, bool t) { lcd_write((const uint8_t *)"!", t); }
#endif
static const struct gn_post_callbacks post_cb = { 0, seconds, installed, changed, trouble };
static void every_letter(uint8_t *b)
{
	static uint8_t text[GN_LETTER_MAX];
	struct gn_letter l;
	struct gn_addr a = { { b[0], b[1], b[2], b[3] } };
	struct gn_app_name n = { "SHOP" };
	uint8_t box = gn_archive_box(&archive, gn_post_next(&post));
	if (gn_archive_letter(&archive, box, b[4], &l, text) && gn_archive_mark_read(&archive, box)) lcd_write(text, l.len);
	if (gn_archive_compose(&archive, a, b[5], seconds(0), b, 9)) gn_archive_delete(&archive, gn_archive_find(&archive, a));
	if (gn_archive_has(&archive, &n) && gn_archive_take(&archive, &n, &l, text)) gn_post_app_send(&post, &n, a, text, l.len);
}
#endif
static void reply(void *c, const struct gn_reply *r)
{
#ifdef WITH_ARCHIVE
	if (gn_post_reply(&post, r, k_uptime_get())) return;
#endif
#ifdef WITH_UI
	gn_ui_reply(&interface, r);
	return;
#endif
	lcd_write((const void *)r, sizeof *r);
}
static void news(void *c, uint8_t n)
{
#ifdef WITH_ARCHIVE
	gn_post_news(&post, n);
#endif
#ifdef WITH_UI
	gn_ui_news(&interface, n);
	return;
#endif
	lcd_write(&n, 1);
}
static void live(void *c, struct gn_addr s, uint8_t t, enum gn_trust tr, const uint8_t *x, size_t n)
{
#ifdef WITH_ARCHIVE
	gn_post_live(&post, s, t, tr, x, n);
#endif
	lcd_write(x, n);
}
static void other_key(void *c, uint32_t k, bool r) { lcd_write((uint8_t *)&k, 2); }
static void silent(void *c, bool s) { gpio_pin_configure(D(gpiob), 8, s ? GPIO_OUTPUT_LOW | GPIO_OPEN_DRAIN : GPIO_INPUT); }
static void mismatch(void *c, uint8_t v) { lcd_write(&v, 1); }
static const struct gn_screen_callbacks cb = { 0, w, reply, news, live, other_key, silent, mismatch };
static void every_question(uint8_t *b, int64_t t)
{
	struct gn_addr a = { { b[0], b[1], b[2], b[3] } };
	gn_screen_ask(&scr, b[0], t);
	gn_screen_fetch(&scr, b[1], t);
	gn_screen_remove(&scr, b[1], t);
	gn_screen_send(&scr, b[2], a, GN_MSG, false, b, 20, t);
	gn_screen_broadcast(&scr, b, 20, t);
	gn_screen_told(&scr, b[3], t);
	gn_screen_peer(&scr, a, t);
	gn_screen_conflict(&scr, b[1], t);
	gn_screen_accept(&scr, a, b, t);
	gn_screen_set_address(&scr, a, t);
	gn_screen_choose(&scr, b, true, t);
	gn_screen_enter(&scr, (char *)b, t);
}
#endif
#ifdef WITH_FORTH
#include "files.h"
#include "forth.h"
#ifndef WITH_UI
static struct gn_files app_files = { { 0, fsize, fread_at, fwrite_at, fremove, fcount }, { "SHOP" }, { { 0 } }, 0, { 0 } };
static struct gn_forth forth;
#endif
static const struct spi_dt_spec ram = SPI_DT_SPEC_GET(DT_NODELABEL(sram), SPI_WORD_SET(8) | SPI_TRANSFER_MSB, 0);
static bool ram_transfer(uint8_t command, uint32_t addr, uint8_t *data)
{
	uint8_t head[4] = { command, addr >> 16, addr >> 8, addr };
	struct spi_buf b[2] = { { head, 4 }, { data, GN_FORTH_LINE } }, skip[2] = { { NULL, 4 }, { data, GN_FORTH_LINE } };
	struct spi_buf_set tx = { b, command == 2 ? 2 : 1 }, rx = { skip, 2 };
	return !(command == 2 ? spi_write_dt(&ram, &tx) : spi_transceive_dt(&ram, &tx, &rx));
}
static bool ram_read(void *c, uint32_t a, uint8_t *d) { return ram_transfer(3, a, d); }
static bool ram_write(void *c, uint32_t a, const uint8_t *d) { return ram_transfer(2, a, (uint8_t *)d); }
#ifdef WITH_UI
static bool card(void *c, bool on) { return on ? !fs_mount(&sd) : !fs_unmount(&sd); }
static const struct gn_apps_host apps_host = { 0, ram_read, ram_write, card };
#else
static int src(void *c) { return -1; }
static void out(void *c, const uint8_t *t, size_t n) { lcd_write(t, n); }
static void scr_out(void *c, unsigned x, unsigned y, const uint8_t *t, size_t n) { lcd_write(t, n); }
static void cls(void *c) { lcd_write((const uint8_t *)"", 1); }
static int32_t key(void *c, bool take) { return take; }
static bool tx(void *c, struct gn_addr a, const uint8_t *d, size_t n) { lcd_write(d, n); return true; }
static bool rx(void *c, struct gn_addr *a, uint8_t *d, size_t *n)
{
	struct gn_app_name name;
	*n = 0;
	return d && gn_app_name(&name, (char *)d) && gn_app_unwrap(&name, d, gn_app_wrap(d, &name, d, 1));
}
static const struct gn_forth_host forth_host = { 0, ram_read, ram_write, src, out, scr_out, cls, key, tx, rx,
	&app_files, gn_files_lines, gn_files_get, gn_files_put, gn_files_erase, true };
static void run_forth(void)
{
	gn_forth_init(&forth, &forth_host, 128 * 1024);
	if (gn_forth_run(&forth, k_uptime_get(), 1000) == GN_FORTH_FAILED)
		lcd_write((const uint8_t *)gn_forth_error_text(forth.error), 1);
	gn_forth_stop(&forth);
}
#endif
#endif
static void mesh_rx(void *a, void *b, void *c)
{
	uint8_t x[32];
#ifdef WITH_CONSOLE
	gn_screen_init(&scr, &cb, k_uptime_get());
#endif
#ifdef WITH_ARCHIVE
	if (gn_archive_load(&archive, &flash_fs)) gn_post_init(&post, &archive, &scr, &post_cb);
#endif
#ifdef WITH_DISPLAY
	gn_display_init(&display, &display_host);
#endif
#ifdef WITH_UI
	gn_apps_init(&apps, &apps_host, &archive, &post);
	if (gn_contacts_load(&contacts, &flash_fs)) gn_ui_init(&interface, &ui_host, &archive, &post, &contacts, &apps);
#endif
	uart_irq_callback_user_data_set(D(usart0), isr, &esp_rx);
	uart_irq_rx_enable(D(usart0));
	for (;;) {
		uint32_t n = ring_buf_get(&esp_rx, x, sizeof x);
#ifdef WITH_CONSOLE
		for (uint32_t i = 0; i < n; i++) gn_screen_push(&scr, x[i], k_uptime_get());
		gn_screen_run(&scr, k_uptime_get());
#ifdef WITH_ARCHIVE
#ifdef WITH_UI
#ifdef WITH_KEYBOARD
		uint32_t key;
		while (k_msgq_get(&typed, &key, K_NO_WAIT) == 0) gn_ui_key(&interface, key);
#else
		if (n) gn_ui_key(&interface, x[0]);
#endif
		gn_ui_run(&interface, k_uptime_get());
#ifdef WITH_DISPLAY
		if (!n && !gn_display_ok(&display) && gn_display_init(&display, &display_host)) gn_ui_redraw(&interface);
#endif
#endif
		gn_post_run(&post, k_uptime_get());
#ifndef WITH_UI
		every_letter(x);
#endif
#endif
#ifndef WITH_UI
		if (!gn_screen_busy(&scr)) every_question(x, gn_screen_next(&scr));
#endif
#endif
		k_msleep(n ? 1 : 5);
	}
}
K_MSGQ_DEFINE(keys, 1, 16, 1);
static void keyboard(void *a, void *b, void *c)
{
	uint8_t x;
	uart_irq_callback_user_data_set(D(usart2), isr, &kbd_rx);
	uart_irq_rx_enable(D(usart2));
#ifdef WITH_KEYBOARD
	static struct gn_keyboard board;
	gn_keyboard_init(&board);
	for (;;) {
		bool any = ring_buf_get(&kbd_rx, &x, 1);
		uint32_t key = any ? gn_keyboard_push(&board, x, k_uptime_get()) : gn_keyboard_run(&board, k_uptime_get());
		if (key == GN_KEY_KEYBOARD) gpio_pin_toggle(D(gpiob), 0);
		else if (key) k_msgq_put(&typed, &key, K_NO_WAIT);
		if (!any) k_msleep(5);
	}
#else
	for (;;) { if (ring_buf_get(&kbd_rx, &x, 1)) k_msgq_put(&keys, &x, K_NO_WAIT); else k_msleep(5); }
#endif
}
static void background(void *a, void *b, void *c)
{
	struct rtc_time t;
	struct wdt_timeout_cfg w = { .window = { 0, 2000 }, .flags = WDT_FLAG_RESET_SOC };
	struct dac_channel_cfg d = { .channel_id = 0, .resolution = 12 };
	wdt_install_timeout(D(fwdgt), &w);
	wdt_setup(D(fwdgt), 0);
	dac_channel_setup(D(dac), &d);
	for (;;) {
		rtc_get_time(D(rtc0), &t);
		rtc_set_time(D(rtc0), &t);
		dac_write_value(D(dac), 0, t.tm_sec);
		wdt_feed(D(fwdgt), 0);
		k_msleep(500);
	}
}
/* Stacks as in docs/firmware-arch.md, without the three tasks the ESP32-C3 has taken over. */
K_THREAD_DEFINE(t2, 1024, mesh_rx, 0, 0, 0, 2, 0, 0);
K_THREAD_DEFINE(t4, 512, keyboard, 0, 0, 0, 4, 0, 0);
K_THREAD_DEFINE(t6, 1024, background, 0, 0, 0, 6, 0, 0);
static void ui(void *a, void *b, void *c)
{
	uint8_t x[16];
	for (;;) {
		k_msgq_get(&keys, x, K_FOREVER);
		lcd_write(x, 1);
#if defined(WITH_FORTH) && !defined(WITH_UI)
		run_forth();
#endif
#ifdef CONFIG_FILE_SYSTEM_LITTLEFS
		files("/lfs/a", x, sizeof x);
#endif
#ifdef CONFIG_FAT_FILESYSTEM_ELM
		fs_mount(&sd);
		files("/SD:/a", x, sizeof x);
		fs_unmount(&sd);
#endif
	}
}
K_THREAD_DEFINE(t5, 4096, ui, 0, 0, 0, 5, 0, 0);
#ifdef CONFIG_FILE_SYSTEM_LITTLEFS
FS_FSTAB_DECLARE_ENTRY(DT_NODELABEL(lfs1));
#endif
int main(void)
{
#ifdef CONFIG_FILE_SYSTEM_LITTLEFS
	fs_mount(&FS_FSTAB_ENTRY(DT_NODELABEL(lfs1)));
#endif
	return 0;
}
