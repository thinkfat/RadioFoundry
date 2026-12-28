// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 as samples (docs/spec/m17.md 2, air-interface.md 6): whole calls through the soft modem's transmit filter, a
// modeled channel (a receive path of limited band, clock and tuning errors, noise as a discriminator gives it) and an
// 8 kHz tap, back through the soft modem, the framer and the call layer. It counts wrong symbols and lost voice.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_softmodem.h"
#include "air/air_syms.h"
#include "m17/m17_call.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng(void)
{
	static uint32_t x = 0x4D314131;

	x ^= x << 13;
	x ^= x >> 17;
	return x ^= x << 5;
}

static double gauss(void)
{
	double u = (rng() % 1000000 + 1) / 1000001.0, v = (rng() % 1000000) / 1000000.0;

	return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

// ── A call as symbols, then as 24 kHz samples from the transmit filter ──
#define PERIODS		100		// of 40 ms
#define SYMS		((PERIODS + 4) * M17_FRAME_SYMS)
#define TX_HZ		24000
#define CPK		4000		// counts per kHz
#define IDLE		2400		// samples of noise before and after
#define TX_N		(SYMS * 5 + 200)

static uint8_t sent[SYMS];		// a dibit each
static uint32_t nsent;
static int16_t wave[TX_N];
static uint32_t nwave, lead;

static void voice_of(unsigned n, uint8_t v[M17_VOICE_BYTES])
{
	for (unsigned i = 0; i < M17_VOICE_BYTES; i++)
		v[i] = (uint8_t)(n * 73 + i * 151 + (n >> 2) * i);
}

static void make_call(void)
{
	static const hal_baseband_t path = { .tx_rate_hz = TX_HZ, .tx_hi_hz = 3600, .tx_counts_per_khz = CPK };
	m17_lsf_t l = { .dst = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }, .src = { 0, 0, 0, 0x9F, 0xDD, 0x51 },
			.type = M17_TYPE_VOICE_CLEAR };
	static m17_call_tx_t tx;
	static air_softmodem_tx_t m;
	uint8_t v[M17_VOICE_BYTES];
	unsigned n = 0;
	uint16_t first;

	nsent = nwave = 0;
	CHECK(air_softmodem_tx_filter_open(&m, &m17_air_mode.profile, &path), "the transmit filter opens");
	m17_call_tx_begin(&tx, &l);
	while (!m17_call_tx_done(&tx)) {
		uint16_t r = m17_call_tx_ready(&tx, &first);

		if (!r) {
			voice_of(n, v);
			if (n++ < 2 * PERIODS - 2)
				m17_call_tx_voice(&tx, v);
			else
				m17_call_tx_end(&tx, v);
			continue;
		}
		for (uint16_t i = 0; i < r; i++) {
			sent[nsent] = air_sym_get(m17_call_tx_syms(&tx), (uint16_t)(first + i));
			nwave += air_softmodem_tx_sym(&m, sent[nsent++], wave + nwave);
		}
		m17_call_tx_sent(&tx, r);
	}
	for (uint8_t k = 0; k < air_softmodem_tx_tail(&m); k++)
		nwave += air_softmodem_tx_sym(&m, AIR_SOFTMODEM_TX_NONE, wave + nwave);
	lead = m.lead;
}

// ── The channel: to an 8 kHz tap ──
#define TAP_N		(TX_N / 3 + 2 * IDLE)
static double chan[TX_N + 6 * IDLE];
static int16_t tap[TAP_N];
static uint32_t ntap;

typedef struct {
	double hi_hz;		// the receive path's edge
	double ppm;		// the transmitter's symbol clock against ours
	double off_hz;		// its carrier's
	double noise_hz;	// deviation noise in 0-2400 Hz, rms
	bool rising;		// ... rising with frequency
	double gain;		// counts per count
	const char *what;
} chan_t;

static void channel(const chan_t *c)
{
	enum { HALF = 60 };
	double h[2 * HALF + 1], sum = 0, last = 0, scale;
	uint32_t n = nwave + 6 * IDLE;

	// Noise of the asked rms in 0-2400 Hz. White at 24 kHz has a fifth of its power there; its difference
	// (2 sin(pi f / 24000)) a power of 0.0068 of the input's
	scale = c->noise_hz * CPK / 1000 * (c->rising ? 1 / sqrt(0.02565) : sqrt(5));
	for (uint32_t i = 0; i < n; i++) {
		double g = gauss();
		bool on = i >= 3 * IDLE && i - 3 * IDLE < nwave;

		chan[i] = (on ? wave[i - 3 * IDLE] + c->off_hz * CPK / 1000 : 0) +
			  (on ? scale : 2500 * CPK / 1000.0) * (c->rising ? g - last : g);
		last = g;
	}
	for (int i = -HALF; i <= HALF; i++) {
		double x = 2 * M_PI * c->hi_hz / TX_HZ * i;

		h[i + HALF] = (i ? sin(x) / x : 1) * (0.54 + 0.46 * cos(M_PI * i / HALF));
		sum += h[i + HALF];
	}
	// The tap's samples fall anywhere between the channel's: the filter is read there
	ntap = 0;
	for (double t = HALF + 0.37; t < n - HALF - 1 && ntap < TAP_N; t += 3 * (1 + c->ppm * 1e-6)) {
		long at = lround(t);
		double fr = t - (double)at, v = 0;

		for (int i = -HALF; i <= HALF; i++) {
			double y = chan[at + i], s = chan[at + i + (fr > 0 ? 1 : -1)];

			v += (y + (s - y) * fabs(fr)) * h[i + HALF];
		}
		v = v / sum * c->gain;
		tap[ntap++] = (int16_t)lround(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
	}
}

// ── What comes back ──
static struct { unsigned starts, ends, voices, lost, wrong; bool late; } got;
static uint8_t rxs[SYMS + 4000];
static uint32_t nrx;
static air_framer_t fr;
static m17_call_rx_t rx;

static void on_start(const m17_call_t *c, void *ctx) { (void)ctx; got.starts++; got.late = c->late; }
static void on_end(void *ctx) { (void)ctx; got.ends++; }
static void on_voice(const uint8_t *d, void *ctx)
{
	uint8_t v[M17_STREAM_BYTES];

	(void)ctx;
	if (!d) {
		got.lost++;
	} else {
		bool same = false;

		// (by its place, or near it: a late entry's first number isn't known here)
		for (unsigned k = got.voices; k < got.voices + 12 && !same; k++) {
			voice_of(2 * k, v);
			voice_of(2 * k + 1, v + M17_VOICE_BYTES);
			same = !memcmp(v, d, sizeof v);
		}
		got.wrong += !same;
	}
	got.voices++;
}

static const m17_call_sink_t sink = { on_start, NULL, on_voice, on_end };

static void on_chunk(const air_chunk_t *c, void *ctx)
{
	(void)ctx;
	for (uint16_t i = 0; i < c->nsyms && nrx < sizeof rxs; i++)
		rxs[nrx++] = air_sym_get(c->hard, i);
	air_framer_rx(&fr, c);
	m17_call_rx_tick(&rx, c->t_us + c->nsyms * 1000000u / 4800u);
}

static double run(const chan_t *c)
{
	static air_softmodem_t m;
	static uint8_t fbuf[M17_FRAME_BYTES];
	static int8_t sbuf[M17_FRAME_SYMS];
	uint32_t best = 0, errs = 0, n = 0, at = 0;

	channel(c);
	memset(&got, 0, sizeof got);
	nrx = 0;
	m17_call_rx_init(&rx, &sink, NULL);
	air_framer_init(&fr, &m17_air_mode, &rx, fbuf, sbuf, M17_FRAME_SYMS);
	CHECK(air_softmodem_rx_open(&m, &m17_air_mode.profile, 8000, 0, 0, on_chunk, NULL), "the receiver opens");
	for (uint32_t i = 0; i < ntap; i += 256)
		air_softmodem_rx(&m, tap + i, (uint16_t)(ntap - i < 256 ? ntap - i : 256), 0xFFF00000u + i * 125u);
	// Where the call sits among the symbols out, by its middle; then the errors over all but its first 60 ms
	for (uint32_t o = 0; o + nsent < nrx; o++) {
		uint32_t same = 0;

		for (uint32_t k = 8000; k < 8400; k++)
			same += rxs[o + k] == sent[k];
		if (same > best) {
			best = same;
			at = o;
		}
	}
	for (uint32_t k = 300; k + 300 < nsent; k++, n++)
		errs += rxs[at + k] != sent[k];
	return 100.0 * errs / n;
}

static void test_spectrum(void)
{
	// The transmit samples: what lies past 3.6 kHz, against the whole (Goertzel over a Hann window)
	enum { N = 48000 };
	double in = 0, out = 0, peak = 0, low = 0, edge = 0;

	for (int hz = 25; hz < 12000; hz += 25) {
		double c = 2 * cos(2 * M_PI * hz / TX_HZ), a = 0, b = 0;

		for (uint32_t i = 0; i < N; i++) {
			double t = wave[i + 2000] * (0.5 - 0.5 * cos(2 * M_PI * i / N)) + c * a - b;

			b = a;
			a = t;
		}
		a = a * a + b * b - c * a * b;
		*(hz <= 3650 ? &in : &out) += a;
		if (hz >= 200 && hz <= 1100)
			low += a / 37;		// flat up to 1200 Hz
		if (hz >= 2300 && hz <= 2500)
			edge += a / 9;		// half the power at half the symbol rate, whatever the roll-off
	}
	for (uint32_t i = 0; i < nwave; i++)
		peak = fmax(peak, abs(wave[i]) / (double)CPK);
	printf("  transmit: %.1f dB past 3.65 kHz, %.1f dB at 2.4 kHz, peak deviation %.2f kHz\n", 10 * log10(out / in),
	       10 * log10(edge / low), peak);
	CHECK(fabs(10 * log10(edge / low) + 3) < 0.7, "the pulse's edge");
	CHECK(10 * log10(out / in) < -45, "out of band");
	CHECK(peak > 2.4 && peak < 5.0, "peak %.2f kHz", peak);
}

int main(void)
{
	// Of RUNS calls: the mean of wrong symbols in percent, periods lost, calls entered late
	enum { RUNS = 10 };
	static const struct { chan_t c; double ser; unsigned lost, late; } t[] = {
		{ { 3900, 0, 0, 0, false, 0.5, "clean" }, 0.2, 0, 2 },
		{ { 3200, 0, 0, 0, false, 0.5, "path to 3.2 kHz" }, 0.2, 0, 2 },
		{ { 2700, 0, 0, 0, false, 0.5, "path to 2.7 kHz" }, 0.2, 0, 2 },
		{ { 3200, 100, 500, 0, false, 0.5, "100 ppm, 500 Hz off" }, 0.2, 0, 2 },
		{ { 3200, -100, -1000, 0, false, 0.5, "-100 ppm, 1 kHz low" }, 0.2, 0, 2 },
		{ { 3200, 0, 0, 0, false, 0.05, "a tenth of the level" }, 0.2, 0, 2 },
		{ { 3200, 20, 200, 320, false, 0.5, "white noise 320 Hz" }, 3.0, 5, 2 },
		{ { 3200, 20, 200, 320, true, 0.5, "rising noise 320 Hz" }, 2.6, 5, 2 },
		{ { 3200, 20, 200, 400, true, 0.5, "rising noise 400 Hz" }, 6.5, 20, 4 },
	};

	make_call();
	test_spectrum();
	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
		unsigned late = 0, lost = 0, wrong = 0;
		double ser = 0;

		for (unsigned k = 0; k < RUNS; k++) {
			ser += run(&t[i].c) / RUNS;
			CHECK(got.starts == 1 && got.ends == 1 && got.voices >= PERIODS - 8, "%s: a call in pieces", t[i].c.what);
			late += got.late;
			lost += got.lost;
			wrong += got.wrong - 1;		// (the filled up last frame is no voice of ours)
		}
		printf("  %-22s %5.2f %% symbols wrong; %u of %u calls late, %u of %u periods lost, %u with wrong bits\n",
		       t[i].c.what, ser, late, RUNS, lost, RUNS * PERIODS, wrong);
		// The noise ahead of a call may hold a chance sync that hides its start
		CHECK(ser <= t[i].ser && late <= t[i].late && lost <= t[i].lost && wrong <= 2, "%s", t[i].c.what);
	}
	if (failures) {
		printf("m17AirTest: %d FAILED\n", failures);
		return 1;
	}
	printf("m17AirTest: passed\n");
	return 0;
}
