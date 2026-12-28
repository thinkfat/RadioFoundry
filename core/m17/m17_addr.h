// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 addresses to and from text (docs/spec/m17.md 6). Written from that page alone, see its clean-room rule.
#ifndef RFOUNDRY_M17_ADDR_H
#define RFOUNDRY_M17_ADDR_H

#include <stdbool.h>
#include <stdint.h>

#include "m17.h"

#define M17_CALL_LEN	9			// characters of a callsign
#define M17_ADDR_TEXT	(M17_CALL_LEN + 1)	// the longest text with its NUL: a callsign, or '#' and eight characters

typedef enum {
	M17_ADDR_RESERVED,
	M17_ADDR_CALLSIGN,	// or other text
	M17_ADDR_HASH,		// '#' and up to eight characters. Never a source
	M17_ADDR_APP,		// left to applications: no text form
	M17_ADDR_EVERYONE,	// "@ALL". Only a destination
} m17_addr_kind_t;

m17_addr_kind_t m17_addr_kind(const uint8_t addr[M17_ADDR_BYTES]);
// A callsign, "#..." or "@ALL", in either case. False (out untouched) for text that has no address
bool m17_addr_encode(const char *text, uint8_t out[M17_ADDR_BYTES]);
// False, and an empty string, for the kinds without a text form (reserved, application)
bool m17_addr_decode(const uint8_t addr[M17_ADDR_BYTES], char out[M17_ADDR_TEXT]);

#endif
