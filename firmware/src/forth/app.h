/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Which application a message is for (docs/protocol.md, "Forth Application
 * Protocol"). An APP_DATA begins with the name of the application that sent it,
 * and only the one of that name gets it at the other end. Neither sees the name:
 * whoever runs the application adds and removes it, so an application can read no
 * other's messages.
 */
#ifndef GRIDNET_APP_H
#define GRIDNET_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_APP_NAME_SIZE 8 /* shorter ones are filled up with zeros */

struct gn_app_name {
	uint8_t c[GN_APP_NAME_SIZE];
};

/* From "SHOP", or from "shop.fth" up to the point. 1 to 8 of A-Z, 0-9 and -. */
bool gn_app_name(struct gn_app_name *name, const char *file);
/* The same from exactly these bytes, without any point. Files of applications have
 * such names too. */
bool gn_app_name_from(struct gn_app_name *name, const uint8_t *text, size_t len);
/* Put the name before the `len` bytes at `text`; `out` has room for both. */
size_t gn_app_wrap(uint8_t *out, const struct gn_app_name *name, const uint8_t *text, size_t len);
/* False if there is no name in front that an application can have. The text is what
 * comes after the first GN_APP_NAME_SIZE bytes. */
bool gn_app_unwrap(struct gn_app_name *name, const uint8_t *payload, size_t len);

#endif
