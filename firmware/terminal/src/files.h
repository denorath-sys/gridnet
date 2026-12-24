/* SPDX-License-Identifier: GPL-3.0-only */
/* The flash chip, the memory chip and the SD card, which share a bus. */
#ifndef FILES_H
#define FILES_H

#include "../../src/files/fs.h"

extern const struct gn_fs files;
/* In main.c. Called after everything that may take long, so that the watchdog waits. */
void still_alive(void);
/* For struct gn_machine_host and struct gn_apps_host. */
bool files_mount(void *ctx, bool erase);
bool files_card(void *ctx, bool on);
bool files_ram_read(void *ctx, uint32_t addr, uint8_t *data);
bool files_ram_write(void *ctx, uint32_t addr, const uint8_t *data);

#endif
