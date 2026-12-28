// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An M17 call as a signal, from the firmware's own sources (core/m17 and the soft modem's transmit filter): Codec 2
// 3200 frames in, a signal file out for another M17 receiver. Nothing is transmitted.
//
//   m17tool SRC DST CAN FRAMES.c2 OUT [--iq] [--invert]
//
// SRC, DST: callsigns (DST may be @ALL). FRAMES.c2: raw 8-byte frames, 20 ms each. OUT, 48,000 samples a second, by
// its name: .cf32 (I and Q as 32-bit floats) or .cu8 (as unsigned bytes, 127.5 is 0), both without a header; else WAV,
// 16 bit, one channel with the frequency deviation (5000 counts a kHz: +3 is 12,000), or with --iq two, I and Q, of the carrier at
// 0 Hz. --invert swaps the deviation's sign. Half a second of silence (an unmodulated carrier) goes before and after.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_softmodem.h"
#include "air/air_syms.h"
#include "m17/m17_addr.h"
#include "m17/m17_call.h"

#define RATE		48000
#define COUNTS_PER_KHZ	5000	// the peak, about 3.6 kHz, stays inside 16 bits
#define QUIET		(RATE / 2)

static FILE *out;
static uint32_t frames_out;
static bool iq, invert;
static enum { WAV, CF32, CU8 } format;
static double phase;

static void put16(uint32_t v)
{
	fputc((int)(v & 0xFF), out);
	fputc((int)(v >> 8 & 0xFF), out);
}

static void put32(uint32_t v)
{
	put16(v);
	put16(v >> 16);
}

static void header(void)
{
	uint16_t ch = iq ? 2 : 1;
	uint32_t bytes = frames_out * ch * 2;

	if (format != WAV)
		return;
	fwrite("RIFF", 1, 4, out);
	put32(36 + bytes);
	fwrite("WAVEfmt ", 1, 8, out);
	put32(16);
	put16(1);
	put16(ch);
	put32(RATE);
	put32(RATE * ch * 2u);
	put16(ch * 2u);
	put16(16);
	fwrite("data", 1, 4, out);
	put32(bytes);
}

#define LEVEL	0.6	// the carrier's, of full scale

static void put_iq(double v)
{
	float f = (float)v;		// little-endian, as every host this runs on

	if (format == CF32)
		fwrite(&f, sizeof f, 1, out);
	else if (format == CU8)
		fputc((int)lround(127.5 + 127.5 * v), out);
	else
		put16((uint32_t)(int32_t)lround(32767 * v));
}

static void sample(int v)
{
	if (invert)
		v = -v;
	if (iq) {
		phase += 2 * M_PI * v * 1000.0 / COUNTS_PER_KHZ / RATE;
		put_iq(LEVEL * cos(phase));
		put_iq(LEVEL * sin(phase));
	} else {
		put16((uint32_t)v);
	}
	frames_out++;
}

static void quiet(void)
{
	for (int i = 0; i < QUIET; i++)
		sample(0);
}

int main(int argc, char **argv)
{
	static const hal_baseband_t path = { .tx_rate_hz = RATE, .tx_hi_hz = 3600, .tx_counts_per_khz = COUNTS_PER_KHZ };
	// The codec's frame for silence is not known here: the last frame read fills the end up
	uint8_t v[M17_VOICE_BYTES], last[M17_VOICE_BYTES] = { 0 };
	static air_softmodem_tx_t m;
	static m17_call_tx_t tx;
	int16_t buf[10];
	m17_lsf_t l = { 0 };
	unsigned nv = 0, can;
	uint16_t first;
	FILE *in;

	for (int i = 6; i < argc; i++) {
		iq |= !strcmp(argv[i], "--iq");
		invert |= !strcmp(argv[i], "--invert");
	}
	if (argc < 6) {
		fprintf(stderr, "usage: m17tool SRC DST CAN FRAMES.c2 OUT(.wav|.cf32|.cu8) [--iq] [--invert]\n");
		return 2;
	}
	const char *ext = strrchr(argv[5], '.');

	format = ext && !strcmp(ext, ".cf32") ? CF32 : ext && !strcmp(ext, ".cu8") ? CU8 : WAV;
	iq |= format != WAV;
	can = (unsigned)atoi(argv[3]);
	if (!m17_addr_encode(argv[1], l.src) || m17_addr_kind(l.src) != M17_ADDR_CALLSIGN || !m17_addr_encode(argv[2], l.dst) ||
	    can > 15) {
		fprintf(stderr, "m17tool: a callsign or the access number is not valid\n");
		return 2;
	}
	l.type = (uint16_t)(M17_TYPE_VOICE_CLEAR | can << M17_TYPE_CAN_POS);
	in = fopen(argv[4], "rb");
	out = in ? fopen(argv[5], "wb") : NULL;
	if (!out) {
		perror("m17tool");
		return 1;
	}
	header();
	quiet();
	air_softmodem_tx_filter_open(&m, &m17_air_mode.profile, &path);
	m17_call_tx_begin(&tx, &l);
	while (!m17_call_tx_done(&tx)) {
		uint16_t r = m17_call_tx_ready(&tx, &first);

		if (!r) {
			if (fread(v, 1, sizeof v, in) == sizeof v) {
				memcpy(last, v, sizeof v);
				m17_call_tx_voice(&tx, v);
				nv++;
			} else {
				m17_call_tx_end(&tx, last);
			}
			continue;
		}
		for (uint16_t i = 0; i < r; i++) {
			uint8_t n = air_softmodem_tx_sym(&m, air_sym_get(m17_call_tx_syms(&tx), (uint16_t)(first + i)), buf);

			for (uint8_t k = 0; k < n; k++)
				sample(buf[k]);
		}
		m17_call_tx_sent(&tx, r);
	}
	for (uint8_t i = 0; i < air_softmodem_tx_tail(&m); i++) {
		uint8_t n = air_softmodem_tx_sym(&m, AIR_SOFTMODEM_TX_NONE, buf);

		for (uint8_t k = 0; k < n; k++)
			sample(buf[k]);
	}
	quiet();
	rewind(out);
	header();
	fclose(in);
	if (fclose(out)) {
		perror("m17tool");
		return 1;
	}
	printf("%s: %u voice frames, %.2f s, %s\n", argv[5], nv, (double)frames_out / RATE, iq ? "I and Q" : "deviation");
	return 0;
}
