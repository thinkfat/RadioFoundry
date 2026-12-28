// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 channels in the codeplug (docs/spec/m17-codeplug.md): the codec from the stored bytes to a plain struct the
// radio core sets the M17 engine up from. Bytes in, values out: no engine here. Built with CONFIG_M17
#ifndef RFOUNDRY_M17_CODEPLUG_H
#define RFOUNDRY_M17_CODEPLUG_H

#include <stdbool.h>
#include <stdint.h>
#include "codeplug/codeplug.h"

#define M17_CP_CAN_MAX	15u
#define M17_CP_CAN_ANY	0xFFu	// received: every access number
#define M17_CP_DST_LEN	9u	// a callsign, "@ALL", or '#' and up to eight characters

// A channel's parameter block (2)
#define M17_CP_CHAN_LEN	(2u + M17_CP_DST_LEN)
typedef struct {
	uint8_t tx_can;				// 0..15
	uint8_t rx_can;				// 0..15 or M17_CP_CAN_ANY
	char dst[M17_CP_DST_LEN + 1];		// whom PTT calls, upper case; "" is "@ALL"
} m17_chan_t;

// Decode len bytes of a block (a short one, or none, takes the defaults: access number 0 both ways, "@ALL"). An access
// number out of range reads as 0; a destination with a byte that is no text reads as "?", which has no M17 address, so
// that PTT is refused and never calls everyone in its place
void m17_chan_decode(const uint8_t *b, int len, m17_chan_t *out);
void m17_chan_encode(const m17_chan_t *c, uint8_t out[M17_CP_CHAN_LEN]);

// Channel number's block from its tag (ch read by codeplug_channel); false when it isn't a live M17 channel
bool m17_chan_load(uint16_t number, const channel_t *ch, m17_chan_t *out);
// Write ch at number as an M17 channel (channel-modes.md 2.4): the base record as the safe stand-in, then the tag with
// c's block, transmit allowed unless ch->rx_only; a channel that is M17 already keeps the rest of its tag
bool m17_chan_save(uint16_t number, const channel_t *ch, const m17_chan_t *c);

#endif
