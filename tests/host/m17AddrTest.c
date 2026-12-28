// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 addresses (core/m17/m17_addr.c, docs/spec/m17.md 6): the page's example, the ends of every address range, the
// texts to refuse, then random texts and addresses there and back.
#include <stdio.h>
#include <string.h>

#include "m17/m17_addr.h"

static unsigned failures;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const char alphabet[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";

static uint32_t rnd(void)
{
	static uint32_t x = 0x4D313721;

	x ^= x << 13;
	x ^= x >> 17;
	return x ^= x << 5;
}

static void to_bytes(uint64_t v, uint8_t out[M17_ADDR_BYTES])
{
	for (unsigned i = 0; i < M17_ADDR_BYTES; i++)
		out[i] = (uint8_t)(v >> (40 - 8 * i));
}

static bool encodes(const char *text, uint64_t want)
{
	uint8_t addr[M17_ADDR_BYTES], w[M17_ADDR_BYTES];

	to_bytes(want, w);
	return m17_addr_encode(text, addr) && memcmp(addr, w, sizeof w) == 0;
}

static bool refused(const char *text)
{
	uint8_t addr[M17_ADDR_BYTES], was[M17_ADDR_BYTES];

	memset(addr, 0xA5, sizeof addr);
	memset(was, 0xA5, sizeof was);
	return !m17_addr_encode(text, addr) && memcmp(addr, was, sizeof was) == 0;
}

// want: the text, NULL for an address without one
static bool decodes(uint64_t v, m17_addr_kind_t kind, const char *want)
{
	uint8_t addr[M17_ADDR_BYTES];
	char text[M17_ADDR_TEXT];

	memset(text, 'x', sizeof text);
	to_bytes(v, addr);
	return m17_addr_kind(addr) == kind && m17_addr_decode(addr, text) == (want != NULL) &&
	       strcmp(text, want ? want : "") == 0;
}

static void test_ranges(void)
{
	static const struct {
		uint64_t v;
		m17_addr_kind_t kind;
		const char *text;
	} t[] = {
		{ 0x000000000000, M17_ADDR_RESERVED, NULL },
		{ 0x000000000001, M17_ADDR_CALLSIGN, "A" },
		{ 0x0000009FDD51, M17_ADDR_CALLSIGN, "AB1CD" },		// the page's example
		{ 0xEE6B27FFFFFF, M17_ADDR_CALLSIGN, "........." },
		{ 0xEE6B28000000, M17_ADDR_RESERVED, NULL },
		{ 0xEE6B28000001, M17_ADDR_HASH, "#A" },
		{ 0xF46108FFFFFF, M17_ADDR_HASH, "#........" },
		{ 0xF46109000000, M17_ADDR_APP, NULL },
		{ 0xFFFFFFFFFFFE, M17_ADDR_APP, NULL },
		{ 0xFFFFFFFFFFFF, M17_ADDR_EVERYONE, "@ALL" },
	};

	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
		CHECK(decodes(t[i].v, t[i].kind, t[i].text));
		if (t[i].text)
			CHECK(encodes(t[i].text, t[i].v));
	}
}

static void test_texts(void)
{
	// Each character's value
	for (unsigned i = 1; i < 40; i++) {
		char s[2] = { alphabet[i], 0 };
		CHECK(encodes(s, i));
		CHECK(decodes(i, M17_ADDR_CALLSIGN, s));
	}
	// Lowercase, and trailing spaces: the same address
	CHECK(encodes("ab1cd", 0x9FDD51));
	CHECK(encodes("aB1Cd    ", 0x9FDD51));
	CHECK(encodes("#a       ", 0xEE6B28000001));
	CHECK(encodes("@all", 0xFFFFFFFFFFFF));
	// Other spaces count
	CHECK(encodes(" A", 40));
	CHECK(decodes(40, M17_ADDR_CALLSIGN, " A"));
	CHECK(encodes("A A", 1601));
	CHECK(decodes(1601, M17_ADDR_CALLSIGN, "A A"));
	CHECK(encodes("# A", 0xEE6B28000000 + 40));

	uint8_t addr[M17_ADDR_BYTES];
	char text[M17_ADDR_TEXT];
	CHECK(m17_addr_encode("M17-M17 C", addr) && m17_addr_kind(addr) == M17_ADDR_CALLSIGN);
	CHECK(m17_addr_decode(addr, text) && strcmp(text, "M17-M17 C") == 0);
}

static void test_refused(void)
{
	static const char *const bad[] = {
		"", " ", "         ", "#", "# ", "#        ",		// nothing in it
		"ABCDEFGHIJ", "AB1CD     ", "          ", "#ABCDEFGHI", "#A        ",	// too long
		"@", "@AL", "@ALLX", "@ALL ", " @ALL", "#@ALL", "##A", "A#B", " #A",	// '@' and '#' out of place
	};

	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
		if (!refused(bad[i])) {
			fprintf(stderr, "FAIL: \"%s\" taken\n", bad[i]);
			failures++;
		}
	// Every character outside the alphabet, first, inside and last
	for (int c = 1; c < 256; c++) {
		char first[] = "?B1", mid[] = "A?1", last[] = "AB?", hash[] = "#A?";
		bool known = strchr(alphabet, c) || (c >= 'a' && c <= 'z');

		first[0] = mid[1] = last[2] = hash[2] = (char)c;
		CHECK(refused(first) == (!known && c != '#'));		// "#B1" is an address
		CHECK(refused(mid) == !known);
		CHECK(refused(last) == !known);
		CHECK(refused(hash) == !known);
	}
}

static void test_random(void)
{
	unsigned seen[M17_ADDR_EVERYONE + 1] = { 0 };

	for (unsigned n = 0; n < 50000; n++) {
		char in[M17_ADDR_TEXT] = "", want[M17_ADDR_TEXT];
		bool hash = n & 1;
		unsigned len = 1 + hash + (rnd() >> 8) % (M17_CALL_LEN - hash);
		uint64_t v = 0, place = 1;

		// The number built upward from the first character, not the way the encoder does it
		for (unsigned i = hash; i < len; i++) {
			unsigned d = (rnd() >> 8) % 40;
			in[i] = alphabet[d];
			v += d * place;
			place *= 40;
		}
		if (hash)
			in[0] = '#';
		if (v == 0) {
			CHECK(refused(in));
			continue;
		}
		if (hash)
			v += 0xEE6B28000000;
		memcpy(want, in, sizeof want);
		for (unsigned i = len; want[i - 1] == ' '; i--)
			want[i - 1] = 0;
		CHECK(encodes(in, v));
		CHECK(decodes(v, hash ? M17_ADDR_HASH : M17_ADDR_CALLSIGN, want));
	}
	for (unsigned n = 0; n < 50000; n++) {
		uint64_t v = (uint64_t)(rnd() >> 8) << 24 | rnd() >> 8;
		uint8_t addr[M17_ADDR_BYTES];
		char text[M17_ADDR_TEXT];

		if (n & 1)	// the '#' and application ranges are a small part of all addresses
			v |= 0xE00000000000;
		to_bytes(v, addr);
		seen[m17_addr_kind(addr)]++;
		if (m17_addr_decode(addr, text))
			CHECK(encodes(text, v));
		else
			CHECK(text[0] == 0 && v >= 0xF46109000000);
	}
	CHECK(seen[M17_ADDR_CALLSIGN] && seen[M17_ADDR_HASH] && seen[M17_ADDR_APP]);
}

int main(void)
{
	test_ranges();
	test_texts();
	test_refused();
	test_random();
	if (failures) {
		printf("m17AddrTest: %u FAILED\n", failures);
		return 1;
	}
	printf("m17AddrTest: passed\n");
	return 0;
}
