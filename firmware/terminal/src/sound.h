/* SPDX-License-Identifier: GPL-3.0-only */
/* The loudspeaker: two notes when a message arrives. */
#ifndef SOUND_H
#define SOUND_H

#include <stdbool.h>

void sound_begin(void);
/* Returns at once. `loudness` is from 1 to GN_LOUDEST. Nothing if it is ringing already. */
void sound_ring(unsigned loudness);
/* Needs the fast clock. */
bool sound_rings(void);

#endif
