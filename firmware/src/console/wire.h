/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * What the two processors in a Terminal say to each other over their UART
 * (docs/console.md). The GD32VF103 has screen and keyboard and asks; the
 * ESP32-C3 has the node, the keys and the messages, and answers.
 *
 *     00  COBS( KIND  NUMBER  ...  CRC16 )  00
 *
 * COBS leaves no zero between the two that mark the ends, so a receiver is in
 * step again with the next one, whatever came before: lost bytes, half a frame,
 * or what the ESP32-C3's boot ROM prints. All integers are big-endian.
 */
#ifndef GRIDNET_WIRE_H
#define GRIDNET_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GN_WIRE_VERSION 1
#define GN_WIRE_MAX 252 /* KIND to before the CRC */

/* What is asked, and in the comments, what with -> what the answer holds after
 * its status. An answer is of the same kind, with GN_ANSWER. */
enum gn_wire_kind {
	GN_HELLO = 0x01,      /* version -> version */
	GN_STATUS = 0x02,     /* -> struct gn_status */
	GN_NEXT = 0x03,       /* after 4 -> struct gn_mail */
	GN_REMOVE = 0x04,     /* id 4 -> */
	GN_SEND = 0x05,       /* after 4, dst 4, type, signed, text -> seq 4 */
	GN_CALL_ALL = 0x06,   /* text -> */
	GN_OUTCOME = 0x07,    /* -> seq 4, acknowledged */
	GN_TOLD = 0x08,       /* seq 4 -> */
	GN_PEER = 0x09,       /* address 4 -> struct gn_peer_view */
	GN_CONFLICT = 0x0A,   /* index -> struct gn_conflict_view */
	GN_ACCEPT = 0x0B,     /* address 4, key 32 -> */
	GN_SET_ADDRESS = 0x0C, /* address 4 -> */
	GN_PAIR_SEEK = 0x10,  /* -> */
	GN_PAIR_CHOOSE = 0x11, /* id 8, take over -> */
	GN_PAIR_ENTER = 0x12, /* the code as 4 ASCII digits -> */
	GN_PAIR_STOP = 0x13,  /* -> */
	GN_PAIR_STATE = 0x14, /* -> struct gn_pairing_view */
	GN_KEYS_SEEK = 0x18,  /* Bluetooth keyboards -> */
	GN_KEYS_CHOOSE = 0x19, /* id 8 -> */
	GN_KEYS_STOP = 0x1A,  /* -> */
	GN_KEYS_FORGET = 0x1B, /* -> */
	GN_KEYS_STATE = 0x1C, /* -> struct gn_keys_view; there will be news until GN_KEYS_STOP */

	/* Nobody asked for these. Their number is 0, and they are not answered. */
	GN_NEWS = 0x40, /* a set of enum gn_news */
	GN_LIVE = 0x41, /* src 4, type, trust, text: the only chance to see it */
	GN_KEY = 0x42,  /* on the Bluetooth keyboard: character or enum gn_key 2, still down */

	GN_ANSWER = 0x80,
};

enum gn_wire_status {
	GN_OK,
	GN_NONE,       /* there is no (further) one */
	GN_WHO,        /* say GN_HELLO first */
	GN_BAD,        /* not a request we understand, or not now */
	GN_TOO_LONG,
	GN_FULL,       /* too many messages are waiting */
	GN_FAILED,     /* could not be stored */
	GN_NO_ADDRESS, /* GN_SET_ADDRESS first */
};

/* What there is to ask about. Each stays until the answer named was given. */
enum gn_news {
	GN_NEWS_RESTARTED = 0x01, /* GN_HELLO */
	GN_NEWS_MAIL = 0x02,      /* GN_NEXT: none */
	GN_NEWS_OUTCOME = 0x04,   /* GN_OUTCOME: none */
	GN_NEWS_CONFLICT = 0x08,  /* GN_CONFLICT: none */
	GN_NEWS_PAIRING = 0x10,   /* GN_PAIR_STATE */
	GN_NEWS_STATUS = 0x20,    /* GN_STATUS */
	GN_NEWS_KEYS = 0x40,      /* GN_KEYS_STATE */
};

enum gn_pairing_step {
	GN_PAIR_IDLE,
	GN_PAIR_SEEKING,
	GN_PAIR_ASKING,   /* the chosen one to show its code */
	GN_PAIR_CODE,     /* its light is flashing: GN_PAIR_ENTER */
	GN_PAIR_CHECKING,
	GN_PAIR_DONE,
	GN_PAIR_WRONG,    /* choose again for a new code */
	GN_PAIR_SILENT,   /* no answer */
	GN_PAIR_UNSTORED, /* the Adapter has agreed, but we could not store it */
};

enum gn_keys_step {
	GN_KEYS_NONE, /* there is no keyboard */
	GN_KEYS_AWAY, /* it is not connected */
	GN_KEYS_HERE,
	GN_KEYS_SEEKING,
	GN_KEYS_ASKING,     /* the chosen one */
	GN_KEYS_CODE,       /* is to be typed on it */
	GN_KEYS_REFUSED,    /* no answer, a wrong code, or it does not take one */
	GN_KEYS_UNSUITABLE, /* it is paired with us, but has no keys that we understand */
	GN_KEYS_UNSTORED,   /* it is, but we could not store that */
};

#define GN_FINGERPRINT_SIZE 12 /* six groups of four digits, 2 bytes each */

/* Send `len` bytes, KIND first. `write` is called a few times for each frame. If
 * it cannot take something, it may drop it: the frame is then damaged and
 * comes again. `frame` has room for the CRC, two bytes more. */
void gn_wire_send(uint8_t *frame, size_t len, void (*write)(void *ctx, const uint8_t *data, size_t len), void *ctx);

struct gn_line {
	uint16_t len;
	uint8_t buf[GN_WIRE_MAX + 3];
};

/* The size of the frame that `byte` completes, which is in line->buf until the
 * next call, or 0. */
size_t gn_line_push(struct gn_line *line, uint8_t byte);

#endif
