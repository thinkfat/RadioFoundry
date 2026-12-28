// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 addresses (m17_addr.h, docs/spec/m17.md 6).
#include "m17_addr.h"

#include <string.h>

#define BASE		40u
#define HASH_BASE	0xEE6B28000000ull	// 40^9: '#' texts count from here
#define APP_BASE	0xF46109000000ull	// 40^9 + 40^8
#define EVERYONE	0xFFFFFFFFFFFFull

static const char alphabet[BASE + 1] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
static const char everyone[] = "@ALL";

static char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static uint64_t addr_value(const uint8_t addr[M17_ADDR_BYTES])
{
	uint64_t v = 0;

	for (unsigned i = 0; i < M17_ADDR_BYTES; i++)
		v = v << 8 | addr[i];
	return v;
}

static m17_addr_kind_t value_kind(uint64_t v)
{
	if (v == 0 || v == HASH_BASE)
		return M17_ADDR_RESERVED;
	if (v < HASH_BASE)
		return M17_ADDR_CALLSIGN;
	if (v < APP_BASE)
		return M17_ADDR_HASH;
	return v == EVERYONE ? M17_ADDR_EVERYONE : M17_ADDR_APP;
}

static bool is_everyone(const char *text)
{
	unsigned i = 0;

	while (everyone[i] && upper(text[i]) == everyone[i])
		i++;
	return !everyone[i] && !text[i];
}

// The base-40 number of up to max characters. 0 when refused: only spaces give that number, and they are refused too
static uint64_t text_value(const char *text, unsigned max)
{
	uint64_t v = 0;
	unsigned n = 0;

	while (text[n])
		if (++n > max)
			return 0;
	while (n--) {		// the first character is the lowest digit
		const char *p = strchr(alphabet, upper(text[n]));

		if (!p)
			return 0;
		v = v * BASE + (uint32_t)(p - alphabet);
	}
	return v;
}

m17_addr_kind_t m17_addr_kind(const uint8_t addr[M17_ADDR_BYTES])
{
	return value_kind(addr_value(addr));
}

bool m17_addr_encode(const char *text, uint8_t out[M17_ADDR_BYTES])
{
	bool hash = text[0] == '#';
	uint64_t v;

	if (is_everyone(text)) {
		v = EVERYONE;
	} else {
		v = hash ? text_value(text + 1, M17_CALL_LEN - 1) : text_value(text, M17_CALL_LEN);
		if (v == 0)
			return false;
		if (hash)
			v += HASH_BASE;
	}
	for (unsigned i = M17_ADDR_BYTES; i-- > 0; v >>= 8)
		out[i] = (uint8_t)v;
	return true;
}

bool m17_addr_decode(const uint8_t addr[M17_ADDR_BYTES], char out[M17_ADDR_TEXT])
{
	uint64_t v = addr_value(addr);
	m17_addr_kind_t kind = value_kind(v);
	uint16_t part[3];
	unsigned n = 0;

	out[0] = 0;
	if (kind == M17_ADDR_EVERYONE) {
		memcpy(out, everyone, sizeof everyone);
		return true;
	}
	if (kind != M17_ADDR_CALLSIGN && kind != M17_ADDR_HASH)
		return false;
	if (kind == M17_ADDR_HASH) {
		v -= HASH_BASE;
		out[n++] = '#';
	}
	// Long division in 16-bit pieces: no 64-bit division routine. The value's range ends it within the buffer
	part[0] = (uint16_t)(v >> 32);
	part[1] = (uint16_t)(v >> 16);
	part[2] = (uint16_t)v;
	while (part[0] | part[1] | part[2]) {
		uint32_t rem = 0;

		for (unsigned i = 0; i < 3; i++) {
			uint32_t d = rem << 16 | part[i];

			part[i] = (uint16_t)(d / BASE);
			rem = d % BASE;
		}
		out[n++] = alphabet[rem];
	}
	out[n] = 0;
	return true;
}
