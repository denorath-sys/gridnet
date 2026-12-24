/* SPDX-License-Identifier: GPL-3.0-only */
/* Not the bootloader: its two big parts, reading a file from the SD card and
 * checking its signature, linked together to be measured. */
#include "ff.h"
#include "monocypher-ed25519.h"

extern int flash(const void *data, unsigned len);
extern const unsigned char key[32];

void _start(void)
{
	static FATFS fs;
	static FIL f;
	static unsigned char b[512], h[64], sig[64];
	unsigned n;
	crypto_sha512_ctx c;

	f_mount(&fs, "", 1);
	f_open(&f, "gridnet_update.bin", FA_READ);
	f_read(&f, sig, 64, &n);
	crypto_sha512_init(&c);
	do {
		f_read(&f, b, sizeof b, &n);
		crypto_sha512_update(&c, b, n);
	} while (n == sizeof b);
	crypto_sha512_final(&c, h);
	if (!crypto_ed25519_check(sig, key, h, 64)) flash(b, sizeof b);
}
