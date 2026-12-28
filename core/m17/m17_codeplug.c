// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 channels in the codeplug (m17_codeplug.h, docs/spec/m17-codeplug.md)
#include "config.h"
#if CONFIG_M17	// the whole file
#include <string.h>
#include "m17/m17_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "codeplug/codeplug_tag.h"

void m17_chan_decode(const uint8_t *b, int len, m17_chan_t *out)
{
	memset(out, 0, sizeof *out);
	if (len >= 1 && b[0] <= M17_CP_CAN_MAX)
		out->tx_can = b[0];
	if (len >= 2 && (b[1] <= M17_CP_CAN_MAX || b[1] == M17_CP_CAN_ANY))
		out->rx_can = b[1];
	for (int i = 0; i < (int)M17_CP_DST_LEN && 2 + i < len && b[2 + i] != 0; i++) {
		uint8_t c = b[2 + i];

		if (c <= ' ' || c > '~') {
			strcpy(out->dst, "?");
			return;
		}
		out->dst[i] = (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
	}
}

void m17_chan_encode(const m17_chan_t *c, uint8_t out[M17_CP_CHAN_LEN])
{
	memset(out, 0, M17_CP_CHAN_LEN);
	out[0] = c->tx_can <= M17_CP_CAN_MAX ? c->tx_can : 0u;
	out[1] = c->rx_can <= M17_CP_CAN_MAX || c->rx_can == M17_CP_CAN_ANY ? c->rx_can : 0u;
	memcpy(&out[2], c->dst, strnlen(c->dst, M17_CP_DST_LEN));
}

bool m17_chan_load(uint16_t number, const channel_t *ch, m17_chan_t *out)
{
	uint8_t b[M17_CP_CHAN_LEN + CODEPLUG_TAG_HEAD_MAX];
	int len;

	if (ch->kind != CODEPLUG_KIND_M17)
		return false;
	len = codeplug_tag_params(number, ch, b, M17_CP_CHAN_LEN);
	if (len < 0)
		return false;
	m17_chan_decode(b, len < (int)M17_CP_CHAN_LEN ? len : (int)M17_CP_CHAN_LEN, out);
	return true;
}

bool m17_chan_save(uint16_t number, const channel_t *ch, const m17_chan_t *mc)
{
	channel_t c = *ch;
	uint8_t blk[M17_CP_CHAN_LEN];
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_M17, .system = CODEPLUG_SYSTEM_NONE,
			     .flags = ch->rx_only ? 0u : CODEPLUG_TAG_TX };

	// The safe stand-in: DMR, receive only (the tag carries transmit allowed)
	c.kind = CODEPLUG_KIND_M17;
	c.system = CODEPLUG_SYSTEM_NONE;
	c.mode = RADIO_MODE_DMR;
	c.rx_only = true;
	m17_chan_encode(mc, blk);
	return codeplug_set_channel(number, &c) && (codeplug_tag_rewrite(number, c.name, &t, blk, sizeof blk) ||
						     codeplug_tag_write(number, c.name, &t, blk, sizeof blk));
}
#endif	// CONFIG_M17
