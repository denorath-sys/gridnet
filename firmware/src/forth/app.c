/* SPDX-License-Identifier: GPL-3.0-only */
#include "app.h"

#include <string.h>

static bool allowed(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
}

bool gn_app_name_from(struct gn_app_name *name, const uint8_t *text, size_t len)
{
	memset(name, 0, sizeof(*name));
	if (!len || len > GN_APP_NAME_SIZE) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		uint8_t c = text[i] >= 'a' && text[i] <= 'z' ? (uint8_t)(text[i] - 'a' + 'A') : text[i];

		if (!allowed(c)) {
			return false;
		}
		name->c[i] = c;
	}
	return true;
}

bool gn_app_name(struct gn_app_name *name, const char *file)
{
	return gn_app_name_from(name, (const uint8_t *)file, strcspn(file, "."));
}

size_t gn_app_wrap(uint8_t *out, const struct gn_app_name *name, const uint8_t *text, size_t len)
{
	memmove(out + GN_APP_NAME_SIZE, text, len);
	memcpy(out, name->c, GN_APP_NAME_SIZE);
	return GN_APP_NAME_SIZE + len;
}

bool gn_app_unwrap(struct gn_app_name *name, const uint8_t *payload, size_t len)
{
	size_t n = 0;

	if (len < GN_APP_NAME_SIZE) {
		return false;
	}
	memcpy(name->c, payload, GN_APP_NAME_SIZE);
	while (n < GN_APP_NAME_SIZE && allowed(name->c[n])) {
		n++;
	}
	if (!n) {
		return false;
	}
	while (n < GN_APP_NAME_SIZE) {
		if (name->c[n++]) {
			return false;
		}
	}
	return true;
}
