// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 calls (core/m17/m17_call.c, docs/spec/m17.md 7): calls built by the transmitter go in chunks of many lengths
// through the framer to the receiver: clean, with noise, joined late, faded, cut off, and between other signals.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_syms.h"
#include "m17/m17_addr.h"
#include "m17/m17_call.h"

static unsigned failures;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static uint32_t rnd(void)
{
	static uint32_t x = 0x4D31372B;

	x ^= x << 13;
	x ^= x >> 17;
	return x ^= x << 5;
}

// ── What the receiver says ──
static struct {
	unsigned starts, updates, ends, voices, lost, wrong;
	int next;		// voice period expected, -1 = take the first good one's
	m17_call_t call;
} got;

// Voice period n of a test call, never the same as another's
static void speech(unsigned n, uint8_t out[M17_STREAM_BYTES])
{
	for (unsigned i = 0; i < M17_STREAM_BYTES; i++)
		out[i] = (uint8_t)(n * 37 + i * 101 + (n >> 3) * i);
	out[0] = (uint8_t)n;
	out[1] = (uint8_t)(n >> 8);
}

static void on_start(const m17_call_t *c, void *ctx) { (void)ctx; got.starts++; got.call = *c; got.next = -1; }
static void on_update(const m17_call_t *c, void *ctx) { (void)ctx; got.updates++; got.call = *c; }
static void on_end(void *ctx) { (void)ctx; got.ends++; }
static void on_voice(const uint8_t *d, void *ctx)
{
	uint8_t want[M17_STREAM_BYTES];

	(void)ctx;
	got.voices++;
	if (d && got.next < 0)
		got.next = d[0] | d[1] << 8;
	if (d) {
		speech((unsigned)got.next, want);
		if (memcmp(d, want, sizeof want))
			got.wrong++;
	} else {
		got.lost++;
	}
	if (got.next >= 0)
		got.next++;
}

static const m17_call_sink_t sink = { on_start, on_update, on_voice, on_end };

// ── The air ──
#define AIR_SYMS	(400 * M17_FRAME_SYMS)
static uint8_t air[AIR_SYMS / 4];
static uint32_t air_len;

static void air_put(const uint8_t *syms, uint16_t first, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++)
		air_sym_put(air + air_len / 4 / 1024 * 1024, (uint16_t)(air_len % 4096), air_sym_get(syms, (uint16_t)(first + i))), air_len++;
}

static uint8_t air_at(uint32_t i) { return air_sym_get(air + i / 4 / 1024 * 1024, (uint16_t)(i % 4096)); }

static void air_random(uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		uint8_t s = (uint8_t)(rnd() >> 24);
		air_put(&s, 0, 1);
	}
}

static m17_lsf_t lsf_of(const char *src, uint16_t type)
{
	m17_lsf_t l = { .type = type };

	CHECK(m17_addr_encode("@ALL", l.dst));
	CHECK(m17_addr_encode(src, l.src));
	return l;
}

// A call of nvoice 20 ms voice frames, put on the air
static void air_call(const m17_lsf_t *l, unsigned nvoice)
{
	static m17_call_tx_t tx;
	static const uint8_t silence[M17_VOICE_BYTES] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	unsigned n = 0;
	uint16_t first;

	m17_call_tx_begin(&tx, l);
	while (!m17_call_tx_done(&tx)) {
		uint16_t r = m17_call_tx_ready(&tx, &first);

		if (!r) {
			uint8_t v[M17_STREAM_BYTES];

			speech(n / 2, v);
			if (n < nvoice)
				CHECK(m17_call_tx_voice(&tx, v + n++ % 2 * M17_VOICE_BYTES));
			else
				m17_call_tx_end(&tx, silence);
			continue;
		}
		if (r > 50)
			r = 50;
		air_put(m17_call_tx_syms(&tx), first, r);
		m17_call_tx_sent(&tx, r);
	}
	CHECK(!m17_call_tx_voice(&tx, silence));
}

static m17_call_rx_t rx;
static air_framer_t fr;
static uint8_t fbuf[M17_FRAME_BYTES];
static int8_t sbuf[M17_FRAME_SYMS];

static void rx_begin(bool soft)
{
	memset(&got, 0, sizeof got);
	got.next = -1;
	m17_call_rx_init(&rx, &sink, NULL);
	air_framer_init(&fr, &m17_air_mode, &rx, fbuf, soft ? sbuf : NULL, M17_FRAME_SYMS);
}

// The air's symbols from..to to the receiver, in chunks of chunk symbols (0: any length); noise: the peak of each of
// four values added to a soft symbol, -1 = hard symbols only
static void rx_air(uint32_t from, uint32_t to, uint16_t chunk, int noise)
{
	uint8_t h[AIR_CHUNK_SYMS_MAX / 4];
	int8_t s[AIR_CHUNK_SYMS_MAX];

	while (from < to) {
		uint16_t n = chunk ? chunk : (uint16_t)(1 + rnd() % AIR_CHUNK_SYMS_MAX);

		if (n > to - from)
			n = (uint16_t)(to - from);
		for (uint16_t i = 0; i < n; i++) {
			uint8_t d = air_at(from + i);
			int v = air_sym_level(d) * AIR_SOFT_OUTER / 3;

			for (int k = 0; noise > 0 && k < 4; k++)
				v += (int)(rnd() % (2u * (unsigned)noise + 1)) - noise;
			s[i] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v);
			air_sym_put(h, i, d);
		}
		// The clock starts near its wrap: a call runs across it
		uint32_t t0 = 0xFFFFFFFFu - 500000u;
		air_chunk_t c = { .t_us = t0 + (uint32_t)((uint64_t)from * 1000000 / 4800), .nsyms = n, .sync_at = -1,
				  .rssi_dbm = -80, .hard = h, .soft = noise < 0 ? NULL : s };
		air_framer_rx(&fr, &c);
		from += n;
	}
}

static void test_clean(void)
{
	static const uint16_t chunks[] = { 0, 1, 24, 72, 96, 144 };
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR | 5 << M17_TYPE_CAN_POS);
	char src[M17_ADDR_TEXT];

	air_len = 0;
	air_random(700);
	air_call(&l, 100);
	air_random(3000);
	for (unsigned k = 0; k < 2 * sizeof chunks / sizeof chunks[0]; k++) {
		rx_begin(k & 1);
		rx_air(0, air_len, chunks[k / 2], k & 1 ? 0 : -1);
		CHECK(got.starts == 1 && got.ends == 1 && got.updates == 0 && !got.call.late && got.call.playable);
		// 50 periods and the silent one with the mark
		CHECK(got.voices == 51 && got.lost == 0 && got.wrong == 1);
		CHECK(!memcmp(&got.call.lsf, &l, sizeof l) && got.call.rssi_dbm == -80);
		CHECK(m17_addr_decode(got.call.lsf.src, src) && !strcmp(src, "AB1CD"));
		CHECK(rx.stats.timeouts == 0 && rx.stats.jumps == 0 && rx.stats.lost == 0);
	}
}

// The preamble alone is no sync, nor is anything else in a call but its own: each lock is the right one
static void test_one_lock(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);

	air_len = 0;
	air_call(&l, 100);
	for (unsigned soft = 0; soft < 2; soft++) {
		rx_begin(soft);
		rx_air(0, air_len - M17_FRAME_SYMS, 72, soft ? 0 : -1);
		CHECK(fr.stats.locks == 1 && rx.stats.lsf_fail == 0 && rx.stats.bad == 0 && got.ends == 1);
	}
}

// Ends: at every point of the frame, and before any voice
static void test_tx_end(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);

	for (unsigned n = 0; n < 6; n++) {
		air_len = 0;
		air_call(&l, n);
		// preamble, link setup, the voice and the frame with the mark, end marker
		CHECK(air_len == (4 + n / 2) * M17_FRAME_SYMS);
		air_random(200);
		rx_begin(false);
		rx_air(0, air_len, 0, -1);
		CHECK(got.starts == 1 && got.ends == 1 && got.voices == n / 2 + 1 && rx.stats.timeouts == 0);
	}
}

static void test_late(void)
{
	m17_lsf_t l = lsf_of("M17-M17 C", M17_TYPE_VOICE_CLEAR);

	air_len = 0;
	air_call(&l, 100);
	for (uint32_t at = 2 * M17_FRAME_SYMS + 1; at < 9 * M17_FRAME_SYMS; at += 97) {
		rx_begin(at & 1);
		rx_air(at, air_len, 0, at & 1 ? 0 : -1);
		CHECK(got.starts == 1 && got.ends == 1 && got.call.late && got.wrong == 1 && got.lost == 0);
		CHECK(!memcmp(&got.call.lsf, &l, sizeof l));
		// Six frames for the link setup data, the first of them cut; the sixth is heard
		CHECK(got.voices + 5 + (at + M17_FRAME_SYMS - 1) / M17_FRAME_SYMS - 2 >= 51 - 1);
	}
}

// A fade of n frames in the middle of a call: random symbols from any point of a frame
static void test_fade(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);
	static uint8_t keep[sizeof air];
	unsigned dented = 0, bridged = 0;

	air_len = 0;
	air_call(&l, 100);
	uint32_t len = air_len;
	memcpy(keep, air, sizeof air);
	for (unsigned run = 0; run < 600; run++) {
		uint32_t frames = run % 9, at = 20 * M17_FRAME_SYMS + rnd() % M17_FRAME_SYMS;

		memcpy(air, keep, sizeof air);
		air_len = at;
		air_random(frames * M17_FRAME_SYMS);
		air_len = len;
		rx_begin(run & 1);
		rx_air(0, len, 72, run & 1 ? 0 : -1);
		if (frames <= 3) {
			// One call, every period accounted for and in its place
			// (a frame hit in part may pass with a few bits wrong: nothing on air tells)
			CHECK(got.starts == 1 && got.ends == 1 && got.voices == 51 && got.wrong <= 3);
			// (one more when a chance match in the fade hid the first frame behind it)
			CHECK(got.lost + got.wrong - 1 <= frames + 2);
			dented += got.wrong - 1;
		} else if (frames >= 8) {
			// (one call when a chance sync in the fade kept it alive)
			CHECK(got.starts == got.ends && (got.starts == 1 || (got.starts == 2 && got.call.late)));
			bridged += got.starts == 1;
		} else {
			CHECK(got.starts == got.ends && got.starts >= 1 && got.starts <= 2);
		}
	}
	CHECK(dented < 30 && bridged <= 5);
	memcpy(air, keep, sizeof air);
}

// Cut off without its end: over after 240 ms
static void test_cut(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);
	unsigned slow = 0;

	air_len = 0;
	air_call(&l, 100);
	air_len = 22 * M17_FRAME_SYMS;
	air_random(20 * M17_FRAME_SYMS);
	for (unsigned run = 0; run < 100; run++) {
		air_len = 22 * M17_FRAME_SYMS;
		air_random(20 * M17_FRAME_SYMS);
		rx_begin(run & 1);
		rx_air(0, 28 * M17_FRAME_SYMS - 1, 24, run & 1 ? 0 : -1);
		CHECK(got.starts == 1 && got.ends == 0);
		rx_air(28 * M17_FRAME_SYMS - 1, 29 * M17_FRAME_SYMS, 24, run & 1 ? 0 : -1);
		slow += got.ends == 0;		// a sync by chance in the noise counts as one
		rx_air(29 * M17_FRAME_SYMS, air_len, 24, run & 1 ? 0 : -1);
		CHECK(got.ends == 1 && got.wrong == 0 && rx.stats.timeouts == 1);
	}
	CHECK(slow <= 10);
	// Our own transmission, a retune
	rx_begin(false);
	rx_air(0, 10 * M17_FRAME_SYMS, 0, -1);
	air_framer_rx_end(&fr);
	air_framer_rx_end(&fr);
	CHECK(got.starts == 1 && got.ends == 1);
}

// The end of one call lost and the next one's start with it, on the same symbol grid; and a new call in its place
static void test_next_caller(void)
{
	m17_lsf_t a = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR), b = lsf_of("W2FBI", M17_TYPE_VOICE_CLEAR);

	air_len = 0;
	air_call(&a, 40);
	air_len = 12 * M17_FRAME_SYMS;
	uint32_t at = air_len;
	air_call(&b, 40);
	rx_begin(false);
	rx_air(0, air_len, 0, -1);
	CHECK(got.starts == 2 && got.ends == 2 && !got.call.late && !memcmp(&got.call.lsf, &b, sizeof b));

	// b without its preamble and link setup frame
	rx_begin(false);
	rx_air(0, at, 48, -1);
	rx_air(at + 2 * M17_FRAME_SYMS, air_len, 48, -1);
	CHECK(got.starts == 2 && got.ends == 2 && got.call.late && !memcmp(&got.call.lsf, &b, sizeof b));
}

static void test_meta(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);
	uint8_t raw[M17_LSF_BYTES], frame[M17_FRAME_BYTES], v[M17_STREAM_BYTES];

	air_len = 0;
	m17_lsf_pack(&l, raw);
	m17_frame_preamble(frame);
	air_put(frame, 0, M17_FRAME_SYMS);
	m17_frame_lsf(frame, raw);
	air_put(frame, 0, M17_FRAME_SYMS);
	for (uint16_t n = 0; n < 30; n++) {
		if (n % 12 == 6) {
			l.meta[n / 6] = 0x42;
			m17_lsf_pack(&l, raw);
		}
		speech(n, v);
		m17_frame_stream(frame, raw, n % 6, (uint16_t)(n | (n == 29 ? M17_FN_LAST : 0)), v);
		air_put(frame, 0, M17_FRAME_SYMS);
	}
	rx_begin(false);
	rx_air(0, air_len, 0, -1);
	CHECK(got.starts == 1 && got.ends == 1 && got.updates == 2 && got.voices == 30 && got.wrong == 0);
	CHECK(!memcmp(&got.call.lsf, &l, sizeof l));
}

// A gateway that names the caller, sends a text and leaves META empty by turns, a superframe each: TYPE's subtype changes
// with it. It is one call, no voice is lost, and the caller stays known
static void test_meta_types(void)
{
	enum { NAME, TEXT, NONE, NAME2 };
	static const uint8_t turns[2][5] = { { NAME, TEXT, NONE, NAME, TEXT }, { TEXT, NAME, NONE, NAME2, TEXT } };

	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *turn = turns[i / 2];
		bool late = i & 1;
		m17_lsf_t l = lsf_of("N0GATE  H", M17_TYPE_VOICE_CLEAR);
		uint8_t raw[M17_LSF_BYTES], frame[M17_FRAME_BYTES], v[M17_STREAM_BYTES], caller[M17_ADDR_BYTES];
		m17_parties_t p;
		uint32_t stream;

		CHECK(m17_addr_encode(i / 2 ? "W2FBI" : "AB1CD", caller));
		air_len = 0;
		m17_frame_preamble(frame);
		air_put(frame, 0, M17_FRAME_SYMS);
		stream = air_len + M17_FRAME_SYMS;
		for (uint16_t n = 0; n < 30; n++) {
			if (n % 6 == 0) {
				uint8_t k = turn[n / 6];

				memset(l.meta, 0, sizeof l.meta);
				l.type = M17_TYPE_VOICE_CLEAR;
				if (k == TEXT)
					memcpy(l.meta, "\x11Hello", 6);
				if (k == NAME || k == NAME2) {
					l.type |= M17_META_CALLSIGNS << M17_TYPE_SUB_POS;
					CHECK(m17_addr_encode(k == NAME2 ? "W2FBI" : "AB1CD", l.meta));
				}
				m17_lsf_pack(&l, raw);
			}
			if (n == 0) {
				m17_frame_lsf(frame, raw);
				air_put(frame, 0, M17_FRAME_SYMS);
			}
			speech(n, v);
			m17_frame_stream(frame, raw, n % 6, (uint16_t)(n | (n == 29 ? M17_FN_LAST : 0)), v);
			air_put(frame, 0, M17_FRAME_SYMS);
		}
		rx_begin(false);
		rx_air(late ? stream : 0, air_len, 0, -1);
		CHECK(got.starts == 1 && got.ends == 1 && got.call.late == late && got.updates == 4);
		// Joined late, the first superframe goes by before the call is known
		CHECK(got.voices == (late ? 25 : 30) && got.lost == 0 && got.wrong == 0);
		CHECK(!memcmp(&got.call.lsf, &l, sizeof l));
		m17_call_parties(&got.call.who, &p);
		CHECK(!memcmp(p.caller, caller, sizeof caller) && p.via && !memcmp(p.via, l.src, sizeof l.src));
	}

	// Encrypted, the subtype is the key length: another one is another call
	m17_lsf_t a = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR | 1 << M17_TYPE_CRYPT_POS), b = a;

	b.type |= 1 << M17_TYPE_SUB_POS;
	air_len = 0;
	air_call(&a, 40);
	air_len = 12 * M17_FRAME_SYMS;
	uint32_t at = air_len;
	air_call(&b, 40);
	rx_begin(false);
	rx_air(0, at, 48, -1);
	rx_air(at + 2 * M17_FRAME_SYMS, air_len, 48, -1);
	CHECK(got.starts == 2 && got.ends == 2);
}

// What isn't clear voice makes a call without voice; packet mode makes none
static void test_types(void)
{
	static const struct { uint16_t type; bool call, voice; } t[] = {
		{ M17_TYPE_VOICE_CLEAR, true, true },
		{ M17_TYPE_VOICE_CLEAR | 0xF000, true, true },	// reserved bits are ignored
		{ M17_TYPE_VOICE_CLEAR | 1 << M17_TYPE_CRYPT_POS, true, false },
		{ M17_TYPE_VOICE_CLEAR | 2 << M17_TYPE_CRYPT_POS, true, false },
		{ M17_TYPE_STREAM | 1 << M17_TYPE_DATA_POS, true, false },
		{ M17_TYPE_STREAM | 3 << M17_TYPE_DATA_POS, true, false },
		{ M17_TYPE_VOICE_CLEAR & ~M17_TYPE_STREAM, false, false },
	};

	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
		m17_lsf_t l = lsf_of("AB1CD", t[i].type);

		air_len = 0;
		air_call(&l, 40);
		rx_begin(false);
		rx_air(0, air_len, 0, -1);
		CHECK(got.starts == t[i].call && got.ends == t[i].call && got.voices == (t[i].voice ? 21 : 0));
		CHECK(got.call.playable == t[i].voice && rx.stats.packets == !t[i].call);
	}
}

// Weak: noise that gives about 4% wrong symbols, and pure noise, which must stay silent
static void test_noise(void)
{
	m17_lsf_t l = lsf_of("AB1CD", M17_TYPE_VOICE_CLEAR);
	unsigned one = 0, whole = 0, lost = 0, wrong = 0;

	air_len = 0;
	air_call(&l, 300);
	air_random(2000);
	for (unsigned run = 0; run < 40; run++) {
		rx_begin(true);
		rx_air(0, air_len, 72, 15);
		// Some miss the link setup frame and enter a few frames late
		one += got.starts == 1 && got.ends == 1 && got.voices >= 138;
		whole += got.voices == 151;
		lost += got.lost;
		wrong += got.wrong - 1;
	}
	printf("weak calls: %u of 40 in one piece, %u from the start, %u of 6040 periods lost, %u with wrong bits\n", one, whole,
	       lost, wrong);
	CHECK(one >= 37 && whole >= 28 && lost < 80 && wrong < 20);

	unsigned locks = 0, starts = 0;
	for (unsigned run = 0; run < 20; run++) {
		air_len = 0;
		air_random(AIR_SYMS);
		rx_begin(run & 1);
		rx_air(0, AIR_SYMS, 72, run & 1 ? 20 : -1);
		starts += got.starts;
		locks += fr.stats.locks;
	}
	printf("noise: %u calls and %u locks to check in %u s\n", starts, locks, 20 * AIR_SYMS / 4800);
	CHECK(starts == 0);
}

// Who speaks: the source, or behind a repeater or gateway what META says
static void test_parties(void)
{
	m17_lsf_t l;
	m17_parties_t p;

	memset(&l, 0, sizeof l);
	CHECK(m17_addr_encode("N0GATE  H", l.src) && m17_addr_encode("@ALL", l.dst));
	CHECK(m17_addr_encode("N1ABC D", l.meta) && m17_addr_encode("M17-TST D", l.meta + M17_ADDR_BYTES));
	l.type = M17_TYPE_VOICE_CLEAR | M17_META_CALLSIGNS << M17_TYPE_SUB_POS;
	m17_call_parties(&l, &p);
	CHECK(p.caller == l.meta && p.via == l.src && p.reflector == l.meta + M17_ADDR_BYTES);
	l.type = 0x7945;	// a gateway's on the air: reserved bits set
	m17_call_parties(&l, &p);
	CHECK(p.caller == l.meta && p.via == l.src && p.reflector == l.meta + M17_ADDR_BYTES);

	// The same bytes under another META type, or encrypted, name nobody
	static const uint16_t others[] = { 0u << M17_TYPE_SUB_POS, 1u << M17_TYPE_SUB_POS, 3u << M17_TYPE_SUB_POS,
		M17_META_CALLSIGNS << M17_TYPE_SUB_POS | 1u << M17_TYPE_CRYPT_POS,
		M17_META_CALLSIGNS << M17_TYPE_SUB_POS | 2u << M17_TYPE_CRYPT_POS };
	for (unsigned i = 0; i < sizeof others / sizeof others[0]; i++) {
		l.type = (uint16_t)(M17_TYPE_VOICE_CLEAR | others[i]);
		m17_call_parties(&l, &p);
		CHECK(p.caller == l.src && p.via == NULL && p.reflector == NULL);
	}

	// Repeated locally, or an echo: no reflector. An originator that is no callsign: the source stays
	l.type = M17_TYPE_VOICE_CLEAR | M17_META_CALLSIGNS << M17_TYPE_SUB_POS;
	memset(l.meta + M17_ADDR_BYTES, 0, M17_ADDR_BYTES);
	m17_call_parties(&l, &p);
	CHECK(p.caller == l.meta && p.via == l.src && p.reflector == NULL);
	memset(l.meta, 0, M17_ADDR_BYTES);
	m17_call_parties(&l, &p);
	CHECK(p.caller == l.src && p.via == NULL && p.reflector == NULL);
	memset(l.meta, 0xFF, M17_ADDR_BYTES);
	m17_call_parties(&l, &p);
	CHECK(p.caller == l.src && p.via == NULL);
}

int main(void)
{
	test_clean();
	test_one_lock();
	test_tx_end();
	test_late();
	test_fade();
	test_cut();
	test_next_caller();
	test_meta();
	test_meta_types();
	test_types();
	test_parties();
	test_noise();
	if (failures) {
		printf("m17CallTest: %u FAILED\n", failures);
		return 1;
	}
	printf("m17CallTest: passed\n");
	return 0;
}
