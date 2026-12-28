// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 frame coding (m17.h, docs/spec/m17.md 3-5).
#include "m17.h"

#include <string.h>

#include "../air/air_syms.h"
#include "../fec/conv.h"
#include "../fec/golay.h"

#define SYNC_BITS	(8 * M17_SYNC_BYTES)
#define TAIL_BITS	4
#define LSF_IN_BITS	(8 * M17_LSF_BYTES + TAIL_BITS)
#define STREAM_IN_BITS	(16 + 8 * M17_STREAM_BYTES + TAIL_BITS)
#define LICH_BITS	96	// four Golay words, ahead of the stream contents

// K = 5 rate 1/2: G1 = 1 + D3 + D4, G2 = 1 + D + D2 + D4 (bit 0 = D^0)
static const fec_conv_code_t code = { 0x19, 0x17 };

static const uint8_t randomizer[M17_PAYLOAD_BITS / 8] = {
	0xD6, 0xB5, 0xE2, 0x30, 0x82, 0xFF, 0x84, 0x62, 0xBA, 0x4E, 0x96, 0x90, 0xD8, 0x98, 0xDD, 0x5D,
	0x0C, 0xC8, 0x52, 0x43, 0x91, 0x1D, 0xF8, 0x6E, 0x68, 0x2F, 0x35, 0xDA, 0x14, 0xEA, 0xCD, 0x76,
	0x19, 0x8D, 0xD5, 0x80, 0xD1, 0x33, 0x87, 0x13, 0x57, 0x18, 0x2D, 0x29, 0x78, 0xC3,
};

// ── Bit places ──
// Payload bit of coded bit i: the interleaver's permutation polynomial
static uint16_t ileave(uint16_t i)
{
	return (uint16_t)((45u * i + 92u * i * i) % M17_PAYLOAD_BITS);
}

static void coded_put(uint8_t *frame, uint16_t i, uint8_t bit)
{
	uint16_t p = ileave(i);

	air_bit_put(frame, (uint16_t)(SYNC_BITS + p), bit ^ air_bit_get(randomizer, p));
}

static uint8_t coded_get(const uint8_t *hard, uint16_t i)
{
	uint16_t p = ileave(i);

	return air_bit_get(hard, (uint16_t)(SYNC_BITS + p)) ^ air_bit_get(randomizer, p);
}

static int8_t coded_soft(const uint8_t *hard, const int8_t *soft, uint16_t i)
{
	uint16_t p = ileave(i);
	int8_t v = air_bit_soft(hard, soft, (uint16_t)(SYNC_BITS + p));

	return air_bit_get(randomizer, p) ? (int8_t)-v : v;
}

// ── Convolutional blocks and their puncturing ──
// P1 (link setup): of every 61 bits the first, then 1 0 1 1 over and over; P2 (stream): every twelfth goes
static bool kept_p1(uint16_t i)
{
	return i % 61 % 4 != 2;
}

static bool kept_p2(uint16_t i)
{
	return i % 12 != 11;
}

// in: nbits input bits, the tail (zero) included. at: the block's first coded bit in the frame
static void conv_put(uint8_t *frame, uint16_t at, const uint8_t *in, uint16_t nbits, bool (*kept)(uint16_t))
{
	uint8_t coded[2 * LSF_IN_BITS / 8];

	fec_conv_encode(&code, in, nbits, coded);
	for (uint16_t i = 0; i < 2 * nbits; i++)
		if (kept(i))
			coded_put(frame, at++, air_bit_get(coded, i));
}

static int conv_get(const uint8_t *hard, const int8_t *soft, uint16_t at, uint16_t nbits, bool (*kept)(uint16_t),
		    m17_fec_work_t *w, uint8_t *out)
{
	for (uint16_t i = 0; i < 2 * nbits; i++)
		w->soft[i] = kept(i) ? coded_soft(hard, soft, at++) : 0;
	return fec_conv_decode(&code, w->soft, nbits, w->dec, out);
}

// ── Link setup ──
// x^16 + x^14 + x^12 + x^11 + x^8 + x^5 + x^4 + x^2 + 1, from 0xFFFF, most significant bit first
uint16_t m17_crc(const uint8_t *p, uint16_t len)
{
	uint16_t r = 0xFFFF;

	while (len--) {
		r ^= (uint16_t)(*p++ << 8);
		for (int b = 0; b < 8; b++)
			r = (uint16_t)(r & 0x8000 ? r << 1 ^ 0x5935 : r << 1);
	}
	return r;
}

void m17_lsf_pack(const m17_lsf_t *l, uint8_t out[M17_LSF_BYTES])
{
	uint16_t crc;

	memcpy(out, l->dst, M17_ADDR_BYTES);
	memcpy(out + 6, l->src, M17_ADDR_BYTES);
	out[12] = (uint8_t)(l->type >> 8);
	out[13] = (uint8_t)l->type;
	memcpy(out + 14, l->meta, M17_META_BYTES);
	crc = m17_crc(out, 28);
	out[28] = (uint8_t)(crc >> 8);
	out[29] = (uint8_t)crc;
}

bool m17_lsf_unpack(const uint8_t in[M17_LSF_BYTES], m17_lsf_t *l)
{
	if (m17_crc(in, M17_LSF_BYTES) != 0)
		return false;
	memcpy(l->dst, in, M17_ADDR_BYTES);
	memcpy(l->src, in + 6, M17_ADDR_BYTES);
	l->type = (uint16_t)(in[12] << 8 | in[13]);
	memcpy(l->meta, in + 14, M17_META_BYTES);
	return true;
}

// ── Frames ──
static void sync_put(uint8_t *frame, uint16_t sync)
{
	frame[0] = (uint8_t)(sync >> 8);
	frame[1] = (uint8_t)sync;
}

void m17_frame_lsf(uint8_t frame[M17_FRAME_BYTES], const uint8_t lsf[M17_LSF_BYTES])
{
	uint8_t in[M17_LSF_BYTES + 1];

	memcpy(in, lsf, M17_LSF_BYTES);
	in[M17_LSF_BYTES] = 0;		// the tail
	sync_put(frame, M17_SYNC_LSF);
	conv_put(frame, 0, in, LSF_IN_BITS, kept_p1);
}

int m17_lsf_get(const uint8_t *hard, const int8_t *soft, m17_fec_work_t *w, uint8_t lsf[M17_LSF_BYTES])
{
	uint8_t out[M17_LSF_BYTES + 1];
	int errs = conv_get(hard, soft, 0, LSF_IN_BITS, kept_p1, w, out);

	if (m17_crc(out, M17_LSF_BYTES) != 0)
		return -1;
	memcpy(lsf, out, M17_LSF_BYTES);
	return errs;
}

void m17_frame_stream(uint8_t frame[M17_FRAME_BYTES], const uint8_t lsf[M17_LSF_BYTES], uint8_t chunk, uint16_t fn,
		      const uint8_t data[M17_STREAM_BYTES])
{
	uint8_t lich[M17_LICH_BYTES], in[2 + M17_STREAM_BYTES + 1];
	uint16_t at = 0;

	memcpy(lich, lsf + 5 * chunk, 5);
	lich[5] = (uint8_t)(chunk << 5);
	sync_put(frame, M17_SYNC_STREAM);
	for (unsigned n = 0; n < 4; n++) {
		const uint8_t *p = lich + n / 2 * 3;	// two words in three bytes
		uint16_t v = (uint16_t)(n & 1 ? (p[1] & 0xF) << 8 | p[2] : p[0] << 4 | p[1] >> 4);
		uint32_t cw = fec_golay24_encode(v);

		for (int b = 23; b >= 0; b--)
			coded_put(frame, at++, (uint8_t)(cw >> b & 1));
	}
	in[0] = (uint8_t)(fn >> 8);
	in[1] = (uint8_t)fn;
	memcpy(in + 2, data, M17_STREAM_BYTES);
	in[2 + M17_STREAM_BYTES] = 0;	// the tail
	conv_put(frame, LICH_BITS, in, STREAM_IN_BITS, kept_p2);
}

void m17_stream_get(const uint8_t *hard, const int8_t *soft, m17_fec_work_t *w, m17_stream_t *s)
{
	uint8_t out[2 + M17_STREAM_BYTES + 1];
	uint16_t at = 0;

	memset(s->lich, 0, sizeof s->lich);
	s->lich_ok = true;
	s->lich_errs = 0;
	for (unsigned n = 0; n < 4; n++) {
		uint8_t *p = s->lich + n / 2 * 3;
		uint32_t cw = 0;
		uint16_t v = 0;

		for (int b = 0; b < 24; b++)
			cw = cw << 1 | coded_get(hard, at++);
		int e = fec_golay24_decode(cw, &v);

		if (e < 0)
			s->lich_ok = false;
		else
			s->lich_errs = (uint8_t)(s->lich_errs + e);
		if (n & 1) {
			p[1] |= (uint8_t)(v >> 8);
			p[2] = (uint8_t)v;
		} else {
			p[0] = (uint8_t)(v >> 4);
			p[1] = (uint8_t)(v << 4);
		}
	}
	s->errs = conv_get(hard, soft, LICH_BITS, STREAM_IN_BITS, kept_p2, w, out);
	s->fn = (uint16_t)(out[0] << 8 | out[1]);
	memcpy(s->data, out + 2, M17_STREAM_BYTES);
}

void m17_frame_preamble(uint8_t frame[M17_FRAME_BYTES])
{
	memset(frame, 0x77, M17_FRAME_BYTES);	// +3 -3: ends on -3, the link setup sync starts on +3
}

void m17_frame_eot(uint8_t frame[M17_FRAME_BYTES])
{
	for (unsigned i = 0; i < M17_FRAME_BYTES; i += 2) {
		frame[i] = 0x55;
		frame[i + 1] = 0x5D;
	}
}

// ── Late entry ──
void m17_lich_reset(m17_lich_t *c)
{
	memset(c, 0, sizeof *c);
}

bool m17_lich_add(m17_lich_t *c, const uint8_t lich[M17_LICH_BYTES])
{
	uint8_t chunk = lich[5] >> 5;

	if (chunk >= M17_LICH_CHUNKS)
		return false;
	memcpy(c->lsf + 5 * chunk, lich, 5);
	c->have |= (uint8_t)(1u << chunk);
	return c->have == (1u << M17_LICH_CHUNKS) - 1 && m17_crc(c->lsf, M17_LSF_BYTES) == 0;
}
