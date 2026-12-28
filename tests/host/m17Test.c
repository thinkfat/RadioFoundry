// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 frames (core/m17, docs/spec/m17.md): the specification's own numbers (CRC test vectors, Golay matrix, interleaver
// and puncturing tables, sync symbols), then frames coded, damaged and read back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_syms.h"
#include "fec/golay.h"
#include "m17/m17.h"
#include "m17/m17_frame.c"

static unsigned failures;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static m17_fec_work_t work;

static uint32_t rnd(void)
{
	static uint32_t x = 0x4D313721;

	x ^= x << 13;
	x ^= x >> 17;
	return x ^= x << 5;
}

static void sample_lsf(uint8_t out[M17_LSF_BYTES])
{
	// To everyone, from AB1CD (the specification's address example), voice, no encryption
	m17_lsf_t l = { .dst = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }, .src = { 0, 0, 0, 0x9F, 0xDD, 0x51 },
			.type = M17_TYPE_STREAM | M17_DATA_VOICE << M17_TYPE_DATA_POS };
	m17_lsf_pack(&l, out);
}

static void test_tables(void)
{
	// Table 2.6
	uint8_t all[256];
	for (unsigned i = 0; i < 256; i++)
		all[i] = (uint8_t)i;
	CHECK(m17_crc(all, 0) == 0xFFFF);
	CHECK(m17_crc((const uint8_t *)"A", 1) == 0x206E);
	CHECK(m17_crc((const uint8_t *)"123456789", 9) == 0x772B);
	CHECK(m17_crc(all, 256) == 0x1C31);

	// The parity half of the Golay generator matrix (D.1), first row = first data bit
	static const uint16_t parity[12] = { 0xC75, 0x63B, 0xF68, 0x7B4, 0x3DA, 0xD99, 0x6CD, 0x367, 0xDC6, 0xA97, 0x93E, 0x8EB };
	for (unsigned i = 0; i < 12; i++) {
		uint32_t data = 0x800u >> i;
		CHECK(fec_golay24_encode((uint16_t)data) == (data << 12 | parity[i]));
	}

	// Rows of the interleaver table (appendix F), and that it is a permutation
	static const uint16_t rows[][2] = { { 0, 0 }, { 1, 137 }, { 18, 74 }, { 50, 42 }, { 91, 139 }, { 92, 92 }, { 115, 115 },
					    { 183, 231 }, { 208, 160 }, { 275, 323 }, { 321, 185 }, { 367, 47 } };
	bool seen[M17_PAYLOAD_BITS] = { false };
	for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++)
		CHECK(ileave(rows[i][0]) == rows[i][1]);
	for (uint16_t i = 0; i < M17_PAYLOAD_BITS; i++) {
		CHECK(!seen[ileave(i)]);
		seen[ileave(i)] = true;
	}

	// Puncturing (appendix E): P1's 61 entries, and what is left of each block
	static const char p1[] = "1101110111011101110111011101110111011101110111011101110111011";
	unsigned lsf = 0, stream = 0;
	CHECK(sizeof p1 - 1 == 61);
	for (uint16_t i = 0; i < 2 * LSF_IN_BITS; i++) {
		CHECK(kept_p1(i) == (p1[i % 61] == '1'));
		lsf += kept_p1(i);
	}
	for (uint16_t i = 0; i < 2 * STREAM_IN_BITS; i++)
		stream += kept_p2(i);
	CHECK(lsf == M17_PAYLOAD_BITS);
	CHECK(stream + LICH_BITS == M17_PAYLOAD_BITS);
	CHECK(randomizer[0] == 0xD6 && randomizer[23] == 0x6E && randomizer[45] == 0xC3);
}

static void check_symbols(const uint8_t *frame, const int8_t *want, unsigned n)
{
	for (uint16_t i = 0; i < n; i++)
		CHECK(air_sym_level(air_sym_get(frame, i)) == want[i]);
}

static void test_symbols(void)
{
	static const int8_t lsf_sync[] = { 3, 3, 3, 3, -3, -3, 3, -3 }, stream_sync[] = { -3, -3, -3, -3, 3, 3, -3, 3 };
	static const int8_t preamble[] = { 3, -3, 3, -3 }, eot[] = { 3, 3, 3, 3, 3, 3, -3, 3, 3 };
	uint8_t lsf[M17_LSF_BYTES], data[M17_STREAM_BYTES] = { 0 }, frame[M17_FRAME_BYTES];

	sample_lsf(lsf);
	m17_frame_preamble(frame);
	check_symbols(frame, preamble, 4);
	CHECK(air_sym_level(air_sym_get(frame, M17_FRAME_SYMS - 1)) == -3);
	m17_frame_eot(frame);
	check_symbols(frame, eot, 9);
	m17_frame_lsf(frame, lsf);
	check_symbols(frame, lsf_sync, 8);
	m17_frame_stream(frame, lsf, 0, 0, data);
	check_symbols(frame, stream_sync, 8);
}

static void test_lsf(void)
{
	uint8_t lsf[M17_LSF_BYTES], got[M17_LSF_BYTES], frame[M17_FRAME_BYTES];
	m17_lsf_t l;

	sample_lsf(lsf);
	CHECK(lsf[12] == 0 && lsf[13] == 5);
	CHECK(m17_lsf_unpack(lsf, &l) && l.src[5] == 0x51 && l.type == 5);
	lsf[3] ^= 4;
	CHECK(!m17_lsf_unpack(lsf, &l));
	lsf[3] ^= 4;

	m17_frame_lsf(frame, lsf);
	CHECK(m17_lsf_get(frame, NULL, &work, got) == 0 && memcmp(got, lsf, sizeof lsf) == 0);
	// The sync is not part of the block
	frame[0] ^= 0xFF;
	CHECK(m17_lsf_get(frame, NULL, &work, got) == 0);
	// A burst of four symbols, wherever it falls: the interleaver spreads it
	for (uint16_t at = M17_SYNC_SYMS; at + 4 <= M17_FRAME_SYMS; at++) {
		for (uint16_t i = at; i < at + 4; i++)
			air_sym_put(frame, i, air_sym_get(frame, i) ^ 1);
		CHECK(m17_lsf_get(frame, NULL, &work, got) == 4 && memcmp(got, lsf, sizeof lsf) == 0);
		for (uint16_t i = at; i < at + 4; i++)
			air_sym_put(frame, i, air_sym_get(frame, i) ^ 1);
	}
	// Noise in its place is refused, but for the CRC's one in 65536
	unsigned taken = 0;
	for (unsigned n = 0; n < 500; n++) {
		for (unsigned i = 0; i < sizeof frame; i++)
			frame[i] = (uint8_t)(rnd() >> 11);
		taken += m17_lsf_get(frame, NULL, &work, got) >= 0;
	}
	CHECK(taken <= 1);
}

static void test_stream(void)
{
	static const uint16_t fns[] = { 0, 1, 0x1234, M17_FN_MAX, M17_FN_LAST | 77 };
	uint8_t lsf[M17_LSF_BYTES], data[M17_STREAM_BYTES], frame[M17_FRAME_BYTES];
	m17_stream_t s;

	sample_lsf(lsf);
	for (unsigned n = 0; n < 200; n++) {
		uint16_t fn = fns[n % 5];
		uint8_t chunk = (uint8_t)(n % M17_LICH_CHUNKS);
		for (unsigned i = 0; i < sizeof data; i++)
			data[i] = (uint8_t)(rnd() >> 7);
		m17_frame_stream(frame, lsf, chunk, fn, data);
		m17_stream_get(frame, NULL, &work, &s);
		CHECK(s.errs == 0 && s.lich_ok && s.fn == fn && memcmp(s.data, data, sizeof data) == 0);
		CHECK(memcmp(s.lich, lsf + 5 * chunk, 5) == 0 && s.lich[5] == chunk << 5);
		// Three wrong symbols, twelve apart
		for (uint16_t i = 0; i < 3; i++) {
			uint16_t at = (uint16_t)(M17_SYNC_SYMS + (n * 5 + 12 * i) % (M17_FRAME_SYMS - M17_SYNC_SYMS));
			air_sym_put(frame, at, air_sym_get(frame, at) ^ 1);
		}
		m17_stream_get(frame, NULL, &work, &s);
		CHECK(s.lich_ok && s.fn == fn && memcmp(s.data, data, sizeof data) == 0);
		CHECK(memcmp(s.lich, lsf + 5 * chunk, 5) == 0);
	}
}

// About one symbol in twenty wrong from noise: the soft values must save frames that hard decisions lose
static void test_soft(void)
{
	uint8_t lsf[M17_LSF_BYTES], got[M17_LSF_BYTES], frame[M17_FRAME_BYTES], hard[M17_FRAME_BYTES];
	int8_t soft[M17_FRAME_SYMS];
	unsigned hard_ok = 0, soft_ok = 0;
	const unsigned frames = 400;

	sample_lsf(lsf);
	for (unsigned n = 0; n < frames; n++) {
		for (unsigned i = 0; i < 6; i++)
			lsf[14 + i] = (uint8_t)(rnd() >> 9);
		uint16_t crc = m17_crc(lsf, 28);
		lsf[28] = (uint8_t)(crc >> 8);
		lsf[29] = (uint8_t)crc;
		m17_frame_lsf(frame, lsf);
		for (uint16_t i = 0; i < M17_FRAME_SYMS; i++) {
			int v = air_sym_level(air_sym_get(frame, i)) * (AIR_SOFT_OUTER / 3);
			for (unsigned k = 0; k < 4; k++)	// near enough to a bell curve
				v += (int)(rnd() >> 8) % 31 - 15;
			v = v > 127 ? 127 : v < -127 ? -127 : v;
			soft[i] = (int8_t)v;
			air_sym_put(hard, i, v >= 64 ? 1 : v >= 0 ? 0 : v > -64 ? 2 : 3);
		}
		hard_ok += m17_lsf_get(hard, NULL, &work, got) >= 0 && memcmp(got, lsf, sizeof lsf) == 0;
		soft_ok += m17_lsf_get(hard, soft, &work, got) >= 0 && memcmp(got, lsf, sizeof lsf) == 0;
	}
	printf("noisy link setup frames read: %u of %u hard, %u soft\n", hard_ok, frames, soft_ok);
	CHECK(soft_ok > hard_ok && soft_ok >= frames * 9 / 10);
}

static void test_late_entry(void)
{
	uint8_t lsf[M17_LSF_BYTES], data[M17_STREAM_BYTES] = { 0 }, frame[M17_FRAME_BYTES];
	m17_lich_t c;
	m17_stream_t s;
	m17_lsf_t l;

	// Joined at frame 4: whole after six frames
	sample_lsf(lsf);
	m17_lich_reset(&c);
	for (uint16_t fn = 4; fn < 10; fn++) {
		m17_frame_stream(frame, lsf, (uint8_t)(fn % 6), fn, data);
		m17_stream_get(frame, NULL, &work, &s);
		CHECK(m17_lich_add(&c, s.lich) == (fn == 9));
	}
	CHECK(memcmp(c.lsf, lsf, sizeof lsf) == 0);
	// META changes at the superframe boundary: the mix is refused until the last chunk is in
	CHECK(m17_lsf_unpack(lsf, &l));
	memset(l.meta, 0x5A, sizeof l.meta);
	m17_lsf_pack(&l, lsf);
	for (uint8_t chunk = 0; chunk < 6; chunk++) {
		m17_frame_stream(frame, lsf, chunk, (uint16_t)(12 + chunk), data);
		m17_stream_get(frame, NULL, &work, &s);
		CHECK(m17_lich_add(&c, s.lich) == (chunk < 2 || chunk == 5));	// 0 and 1 hold no META
	}
	CHECK(memcmp(c.lsf, lsf, sizeof lsf) == 0);
	// Counter values 6 and 7 don't exist
	s.lich[5] = 6 << 5;
	CHECK(!m17_lich_add(&c, s.lich));
}

int main(void)
{
	test_tables();
	test_symbols();
	test_lsf();
	test_stream();
	test_soft();
	test_late_entry();
	if (failures) {
		printf("m17Test: %u FAILED\n", failures);
		return 1;
	}
	printf("m17Test: passed\n");
	return 0;
}
