// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An M17 voice call (m17_call.h, docs/spec/m17.md 7).
//
// The sync is 8 symbols, so it turns up in noise and in payload. Two things follow. A frame that opens a lock must
// prove itself by its contents before anything is made of it. And in a fade the framer may leave a good stream for a
// chance match, so its loss of lock doesn't end a call: the call counts frame periods on the symbol clock and goes on
// when the stream is found again in time.
#include "m17_call.h"
#include "m17_addr.h"

#include <string.h>

#include "../../hal/hal_radio.h"

enum { SYNC_LSF, SYNC_STREAM };
enum { K_BAD, K_LSF, K_STREAM };

#define LOST_FRAMES	6	// periods without a stream sync that end a stream: 240 ms
#define TICK_SLACK_US	5000u	// a frame found again may sit a few symbols late: wait this long before calling it lost

// Corrected bits (docs/spec/m17.md 7 has the measurement). A frame of noise decodes with 26 or more corrected in its
// contents, and few of them pass the LICH's code at all
#define GOOD_ERRS	24	// more: the contents are taken as lost
#define PROOF_ERRS	20	// a lock's first frame ...
#define PROOF_LICH_ERRS	6	// ... and its LICH

// ── Calls ──
void m17_call_parties(const m17_lsf_t *l, m17_parties_t *out)
{
	const uint8_t *origin = l->meta, *reflector = l->meta + M17_ADDR_BYTES;
	m17_addr_kind_t k;

	*out = (m17_parties_t){ .caller = l->src };
	// Encrypted, META holds the cipher's data and the subtype the key length
	if ((l->type >> M17_TYPE_CRYPT_POS & 3) != M17_CRYPT_NONE || (l->type >> M17_TYPE_SUB_POS & 3) != M17_META_CALLSIGNS)
		return;
	if (m17_addr_kind(origin) != M17_ADDR_CALLSIGN)
		return;		// the field is always there: without it the source is all we know
	out->caller = origin;
	out->via = l->src;
	k = m17_addr_kind(reflector);
	if (k == M17_ADDR_CALLSIGN || k == M17_ADDR_HASH)
		out->reflector = reflector;
}

// Whether link setup data goes on with the call in hand. In the clear, TYPE's subtype names the kind of META and may
// change with it; encrypted, it is the key length
static bool same_call(const m17_call_rx_t *c, const uint8_t raw[M17_LSF_BYTES])
{
	const uint8_t *was = c->raw;
	uint16_t diff = (uint16_t)((raw[12] ^ was[12]) << 8 | (raw[13] ^ was[13]));

	if ((was[13] >> M17_TYPE_CRYPT_POS & 3) == M17_CRYPT_NONE)
		diff &= (uint16_t)~(3u << M17_TYPE_SUB_POS);
	return c->active && diff == 0 && !memcmp(raw, was, 2 * M17_ADDR_BYTES);
}

// A META without an originator doesn't take back the one an earlier META of the call named
static void call_take(m17_call_rx_t *c, const uint8_t raw[M17_LSF_BYTES], bool first)
{
	m17_parties_t p;

	memcpy(c->raw, raw, M17_LSF_BYTES);
	m17_lsf_unpack(raw, &c->call.lsf);
	m17_call_parties(&c->call.lsf, &p);
	if (first || p.via != NULL)
		c->call.who = c->call.lsf;
}

static void call_close(m17_call_rx_t *c)
{
	if (!c->active)
		return;
	c->active = false;
	if (c->sink->end)
		c->sink->end(c->ctx);
}

static void call_open(m17_call_rx_t *c, const uint8_t raw[M17_LSF_BYTES], bool late)
{
	uint16_t type;

	call_take(c, raw, true);
	type = c->call.lsf.type;
	c->call.late = late;
	c->call.playable = (type >> M17_TYPE_DATA_POS & 3) == M17_DATA_VOICE &&
			   (type >> M17_TYPE_CRYPT_POS & 3) == M17_CRYPT_NONE;
	c->active = true;
	c->stats.calls++;
	if (late)
		c->stats.late++;
	if (c->sink->start)
		c->sink->start(&c->call, c->ctx);
}

static void stream_open(m17_call_rx_t *c, uint32_t t_us)
{
	c->stream = true;
	c->fn_known = false;
	c->missed = 0;
	c->t_next = t_us;
	m17_lich_reset(&c->lich);
}

static void stream_close(m17_call_rx_t *c)
{
	c->stream = false;
	c->held = false;
	call_close(c);
}

// The link setup data collected from the LICHs is whole
static void take_lich(m17_call_rx_t *c)
{
	const uint8_t *raw = c->lich.lsf;
	bool same = same_call(c, raw);

	if (same && !memcmp(raw, c->raw, M17_LSF_BYTES))
		return;
	if (same) {		// a new META
		call_take(c, raw, false);
		if (c->sink->update)
			c->sink->update(&c->call, c->ctx);
		return;
	}
	call_close(c);		// another caller: the end of the last call and this one's link setup frame were lost
	if ((raw[13] & M17_TYPE_STREAM) != 0)
		call_open(c, raw, true);
}

// A period is over: its voice, or NULL
static void period(m17_call_rx_t *c, const uint8_t *data, bool sync)
{
	c->next_fn = (c->next_fn + 1u) & M17_FN_MAX;
	c->missed = sync ? 0 : (uint8_t)(c->missed + 1);
	if (c->missed >= LOST_FRAMES) {
		c->stats.timeouts++;
		stream_close(c);
	} else if (c->active && c->call.playable && c->sink->voice) {
		c->sink->voice(data, c->ctx);
	}
}

static void period_lost(m17_call_rx_t *c)
{
	c->stats.lost++;
	c->t_next += M17_FRAME_US;
	period(c, NULL, false);
}

// ── The framer's hooks ──
static uint16_t rx_head(const air_frame_t *f, void *ctx)
{
	m17_call_rx_t *c = ctx;

	c->kind = K_BAD;
	if (f->sync_id == SYNC_LSF && !(f->flags & AIR_FRAME_NO_SYNC)) {
		c->errs = m17_lsf_get(f->hard, f->soft, &c->work, c->lsf);
		if (c->errs >= 0)
			c->kind = K_LSF;
		else
			c->stats.lsf_fail++;
		return c->errs >= 0 || c->held ? M17_FRAME_SYMS : 0;
	}
	m17_stream_get(f->hard, f->soft, &c->work, &c->s);
	if (!c->held && (!c->s.lich_ok || c->s.lich[5] >> 5 >= M17_LICH_CHUNKS || c->s.lich_errs > PROOF_LICH_ERRS ||
			 c->s.errs > PROOF_ERRS))
		return 0;
	c->kind = K_STREAM;
	return M17_FRAME_SYMS;
}

static void on_lsf(m17_call_rx_t *c, const air_frame_t *f)
{
	stream_close(c);
	c->stats.fec_bits += (uint32_t)c->errs;
	if (!(c->lsf[13] & M17_TYPE_STREAM)) {
		c->stats.packets++;
		return;
	}
	stream_open(c, f->t_us + M17_FRAME_US);
	c->held = true;
	c->fn_known = true;
	c->next_fn = 0;
	// The LICHs repeat what we have: from here on they only show a change
	memcpy(c->lich.lsf, c->lsf, M17_LSF_BYTES);
	c->lich.have = (1u << M17_LICH_CHUNKS) - 1;
	call_open(c, c->lsf, false);
}

static void on_stream(m17_call_rx_t *c, const air_frame_t *f, bool ok)
{
	bool sync = ok && !(f->flags & AIR_FRAME_NO_SYNC), last = false;

	while (c->stream && (int32_t)(f->t_us - c->t_next) > (int32_t)(M17_FRAME_US / 2))
		period_lost(c);
	if (!c->stream)
		stream_open(c, f->t_us);
	c->held = true;
	c->stats.frames++;
	ok = ok && c->s.errs <= GOOD_ERRS;
	if (ok) {
		uint16_t n = c->s.fn & M17_FN_MAX;
		bool due = !c->fn_known || n == c->next_fn;

		// An end that isn't where the count says is a decoding error, not an end
		last = due && (c->s.fn & M17_FN_LAST);
		if (!due)
			c->stats.jumps++;
		c->next_fn = n;
		c->fn_known = true;
		c->stats.fec_bits += (uint32_t)c->s.errs;
		if (c->s.lich_ok && m17_lich_add(&c->lich, c->s.lich))
			take_lich(c);
	} else {
		c->stats.bad++;
	}
	c->t_next = f->t_us + M17_FRAME_US;
	period(c, ok ? c->s.data : NULL, sync);
	if (last)
		stream_close(c);
}

static void rx_frame(const air_frame_t *f, void *ctx)
{
	m17_call_rx_t *c = ctx;

	if (f->rssi_dbm)
		c->call.rssi_dbm = f->rssi_dbm;
	if (c->kind == K_LSF)
		on_lsf(c, f);
	else
		on_stream(c, f, c->kind == K_STREAM);
}

static void rx_lost(void *ctx)
{
	m17_call_rx_t *c = ctx;

	c->held = false;
}

// Counts the periods no frame came in, and ends a stream that is gone: the framer losing its lock does not
static void rx_tick(uint32_t t_us, void *ctx)
{
	m17_call_rx_t *c = ctx;

	while (c->stream && (int32_t)(t_us - c->t_next) >= (int32_t)(M17_FRAME_US + TICK_SLACK_US))
		period_lost(c);
}

// A call in hand ends with the receiver (our own transmission)
static void rx_end(void *ctx)
{
	stream_close(ctx);
}

const air_mode_t m17_air_mode = {
	.name = "M17",
	.profile = {
		.sym_rate = 4800,
		.levels = 4,
		.shape = AIR_SHAPE_RRC,		// m17.md 2: root raised cosine 0.5
		.shape_param = 50,
		.dev_outer_hz = 2400,
		.timing = AIR_TIMING_CONTINUOUS,
		.bw = RADIO_BW_12K5,
		.sync_every_syms = 0,		// no 24-symbol pattern but the start
		.sync_any_syms = M17_FRAME_SYMS,
		.idle = 0x77,			// +3 -3 +3 -3: the preamble's pattern
		.nsyncs = 3,
		.sync = {
			// The preamble's last 16 symbols and the link setup sync. Two errors at most: the preamble alone
			// is three symbols from it, and would be taken for it all along
			{ .id = SYNC_LSF, .nsyms = 24, .max_errs = 2, .flags = AIR_SYNC_START_ONLY, .frame_at = 16,
			  .syms = { 0x77, 0x77, 0x77, 0x77, 0x55, 0xF7 } },
			{ .id = SYNC_STREAM, .nsyms = 8, .max_errs = 1, .frame_at = 0, .syms = { 0xFF, 0x5D } },
			{ .id = SYNC_LSF, .nsyms = 8, .max_errs = 1, .frame_at = 0, .syms = { 0x55, 0xF7 } },
		},
	},
	.frame_syms = M17_FRAME_SYMS,
	.head_syms = M17_FRAME_SYMS,		// the interleaver spreads everything over the whole frame
	.lost_frames = LOST_FRAMES,
	.head = rx_head,
	.rx_frame = rx_frame,
	.rx_lost = rx_lost,
	.rx_tick = rx_tick,
	.rx_end = rx_end,
};

void m17_call_rx_init(m17_call_rx_t *c, const m17_call_sink_t *sink, void *ctx)
{
	memset(c, 0, sizeof *c);
	c->sink = sink;
	c->ctx = ctx;
}

// ── Transmit ──
enum { TX_PRE, TX_LSF, TX_STREAM, TX_EOT, TX_DONE };

static void tx_whole(m17_call_tx_t *t, uint8_t state)
{
	t->state = state;
	t->sent = 0;
	t->ready = M17_FRAME_SYMS;
}

// The stream frame is whole: both voice frames are in. Nothing of it can go out before, the interleaver mixes them
static void tx_stream(m17_call_tx_t *t)
{
	m17_frame_stream(t->frame, t->lsf, t->chunk, (uint16_t)(t->fn | (t->ending ? M17_FN_LAST : 0)), t->voice);
	t->chunk = (uint8_t)((t->chunk + 1) % M17_LICH_CHUNKS);
	t->fn = (t->fn + 1u) & M17_FN_MAX;
	t->frame_last = t->ending;
	t->ready = M17_FRAME_SYMS;
}

static void tx_fill(m17_call_tx_t *t)
{
	while (t->nvoice < 2)
		memcpy(t->voice + M17_VOICE_BYTES * t->nvoice++, t->silence, M17_VOICE_BYTES);
	tx_stream(t);
}

static void tx_stream_open(m17_call_tx_t *t)
{
	t->state = TX_STREAM;
	t->sent = t->ready = 0;
	t->nvoice = 0;
	if (t->ending)
		tx_fill(t);
}

void m17_call_tx_begin(m17_call_tx_t *t, const m17_lsf_t *l)
{
	memset(t, 0, sizeof *t);
	m17_lsf_pack(l, t->lsf);
	m17_frame_preamble(t->frame);
	tx_whole(t, TX_PRE);
}

uint16_t m17_call_tx_ready(const m17_call_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->ready - t->sent);
}

const uint8_t *m17_call_tx_syms(const m17_call_tx_t *t)
{
	return t->frame;
}

void m17_call_tx_sent(m17_call_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < M17_FRAME_SYMS || t->state == TX_DONE)
		return;
	switch (t->state) {
	case TX_PRE:
		m17_frame_lsf(t->frame, t->lsf);
		tx_whole(t, TX_LSF);
		break;
	case TX_LSF:
		tx_stream_open(t);
		break;
	case TX_STREAM:
		if (t->frame_last) {
			m17_frame_eot(t->frame);
			tx_whole(t, TX_EOT);
		} else {
			tx_stream_open(t);
		}
		break;
	default:
		t->state = TX_DONE;
		t->sent = t->ready = 0;
		break;
	}
}

bool m17_call_tx_wants_voice(const m17_call_tx_t *t)
{
	return t->state == TX_STREAM && t->nvoice < 2;
}

bool m17_call_tx_voice(m17_call_tx_t *t, const uint8_t v[M17_VOICE_BYTES])
{
	if (!m17_call_tx_wants_voice(t))
		return false;
	memcpy(t->voice + M17_VOICE_BYTES * t->nvoice++, v, M17_VOICE_BYTES);
	if (t->nvoice == 2)
		tx_stream(t);
	return true;
}

void m17_call_tx_end(m17_call_tx_t *t, const uint8_t silence[M17_VOICE_BYTES])
{
	if (t->ending)
		return;
	memcpy(t->silence, silence, M17_VOICE_BYTES);
	t->ending = true;
	// (a frame already whole goes out as it is, and one more carries the mark)
	if (m17_call_tx_wants_voice(t))
		tx_fill(t);
}

bool m17_call_tx_done(const m17_call_tx_t *t)
{
	return t->state == TX_DONE;
}
