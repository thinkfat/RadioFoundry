// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 on a channel, the radio core's side (radio_m17.h)
#include "config.h"
#if CONFIG_M17	// the whole file
#include <string.h>
#include "board.h"
#include "codeplug/codeplug_modes.h"
#include "m17/m17_addr.h"
#include "m17/m17_codeplug.h"
#include "radio/radio_bands.h"
#include "ysf/ysf_codeplug.h"
#include "radio/radio_imbe.h"
#include "radio/radio_m17.h"
#include "radio/radio_m17_mem.h"

_Static_assert(M17_VOICE_BYTES == CODEC2_3200_BYTES, "one voice frame size");
_Static_assert(RADIO_M17_ADDR_LEN + 1 == M17_ADDR_TEXT && RADIO_M17_CAN_ANY == M17_CAN_ANY, "one field size");
_Static_assert(M17_CP_DST_LEN == RADIO_M17_ADDR_LEN && M17_CP_CAN_ANY == M17_CAN_ANY, "one field size");

#define PRIME	2u	// a stream frame's voice is queued before a call plays
#define TX_HOLD	4u	// ... and this much before an over's speech starts: only 80 ms of air go ahead of its voice
#define TX_MUTE	4u	// 80 ms: the microphone settles (its start clicked, louder than speech: measured)

static radio_m17_settings_t set;
static m17_chan_t now;			// in force on the channel in use: worked out at each begin and apply, not every tick
static char own[RADIO_M17_ADDR_LEN + 1];	// ... and our callsign
static radio_m17_mem_t *mem;		// while running
static radio_m17_stats_t stats;
static m17_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's
static bool mic;			// a transmission has the modem stream's microphone (radio_imbe.h)

static void set_text(char out[RADIO_M17_ADDR_LEN + 1], const char *in)
{
	size_t n = strnlen(in, RADIO_M17_ADDR_LEN);

	memset(out, 0, RADIO_M17_ADDR_LEN + 1);
	memcpy(out, in, n);
}

void radio_m17_init(void)
{
	memset(&set, 0, sizeof set);
	memset(&now, 0, sizeof now);
	own[0] = '\0';
	mem = NULL;
	mic = false;
}

void radio_m17_settings(radio_m17_settings_t *out)
{
	*out = set;
}

void radio_m17_set_settings(const radio_m17_settings_t *s)
{
	set_text(set.callsign, s->callsign);
	set_text(set.dst, s->dst);
	set.rx_can = s->rx_can > RADIO_M17_CAN_MAX && s->rx_can != RADIO_M17_CAN_ANY ? 0 : s->rx_can;
	set.tx_can = s->tx_can > RADIO_M17_CAN_MAX ? 0 : s->tx_can;
	set.temp_chan = s->temp_chan;
	set.temp = s->temp;
	set_text(set.temp.dst, s->temp.dst);
	if ((set.temp.rx_can > RADIO_M17_CAN_MAX && set.temp.rx_can != RADIO_M17_CAN_ANY) || set.temp.tx_can > RADIO_M17_CAN_MAX)
		set.temp_chan = 0;
}

void radio_m17_channel(uint16_t number)
{
	if (number != set.temp_chan)
		set.temp_chan = 0;
}

bool radio_m17_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_M17 || !radio_m17_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_M17;
	ch->bw = RADIO_BW_12K5;
	return true;
}

void radio_m17_callsign(char out[RADIO_M17_ADDR_LEN + 1])
{
	ysf_radio_t r;

	if (set.callsign[0]) {
		memcpy(out, set.callsign, sizeof set.callsign);
		return;
	}
	ysf_radio_load(&r);
	// YSF's field holds one character more than an M17 address: cut short it would be somebody else's callsign
	set_text(out, strlen(r.callsign) <= RADIO_M17_ADDR_LEN ? r.callsign : "");
}

// What is in force on ch at number (0: the VFO): a live stored M17 channel's tag, or the quick settings for it, else the
// settings
static void take(const channel_t *ch, uint16_t number)
{
	radio_m17_callsign(own);
	if (number != 0 && number == set.temp_chan) {
		now = set.temp;
	} else if (number == 0 || !m17_chan_load(number, ch, &now)) {
		now.rx_can = set.rx_can;
		now.tx_can = set.tx_can;
		memcpy(now.dst, set.dst, sizeof now.dst);
	}
}

uint32_t radio_m17_fit(void)
{
	return board.air != NULL ? m17_engine_fit(board.air) : 0;
}

bool radio_m17_fits(void)
{
	return (radio_m17_fit() & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

static const char *talk(void)
{
	return now.dst[0] ? now.dst : "@ALL";
}

// What is in force as link setup data. Returns what keeps PTT off (RADIO_M17_NO_CALL, RADIO_M17_NO_DST)
static uint8_t identity(m17_lsf_t *l)
{
	uint8_t why = 0;

	memset(l, 0, sizeof *l);
	l->type = (uint16_t)(M17_TYPE_VOICE_CLEAR | (uint16_t)now.tx_can << M17_TYPE_CAN_POS);
	if (!m17_addr_encode(own, l->src) || m17_addr_kind(l->src) != M17_ADDR_CALLSIGN)
		why |= RADIO_M17_NO_CALL;
	if (!m17_addr_encode(talk(), l->dst))
		why |= RADIO_M17_NO_DST;
	return why;
}

static void params(m17_engine_cfg_t *c)
{
	memset(c, 0, sizeof *c);
	c->tx_inhibit = identity(&c->tx) != 0;
	c->rx_can = now.rx_can;
	c->silence = codec2_silence;
}

// ── Voice (the provider's task): the voice path takes one frame a block ──
static void v_start(const m17_call_t *c, void *ctx)
{
	(void)c;
	(void)ctx;
	imbeVoiceRxStart();
}

static void v_voice(const uint8_t *data, void *ctx)
{
	(void)ctx;
	for (uint8_t i = 0; i < M17_STREAM_BYTES; i += M17_VOICE_BYTES)
		imbeVoiceRxFrame(data != NULL ? data + i : codec2_silence, data != NULL ? 0 : IMBE_ERRS_LOST);
}

static void v_end(void *ctx)
{
	(void)ctx;
	imbeVoiceRxEnd();
}

static bool v_tx(uint8_t v[M17_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	return imbeVoiceTxNext(v);
}

static bool v_tx_last(uint8_t v[M17_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	return imbeVoiceTxLast(v);
}

static const m17_engine_hooks_t hooks = { v_start, NULL, v_voice, v_end, v_tx, v_tx_last };

bool radio_m17_begin(const channel_t *ch, uint16_t number)
{
	m17_engine_cfg_t cfg;

	radio_m17_end();
	take(ch, number);
	stats.begins++;
	mem = radio_m17_fits() ? radio_air_engine_get(sizeof(radio_m17_mem_t)) : NULL;
	if (mem == NULL) {
		stats.begin_fails++;
		return false;
	}
#if RFOUNDRY_NO_PCM
	radio_imbe_pcm_block(mem->pcm);
#endif
	codec2_voice_begin(&mem->voice, PRIME, IMBE_VOICE_TX_QUEUE);
	imbeVoiceTxHold(TX_HOLD);
	imbeVoiceTxMic(TX_MUTE);
	params(&cfg);
	if (!m17_engine_begin(&mem->eng, board.air, &cfg, &hooks, NULL)) {
		imbeVoiceEnd();
		mem = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&call_base, 0, sizeof call_base);
	memset(&air_base, 0, sizeof air_base);
	imbeVoiceStart();
	return true;
}

static void mic_set(bool on)
{
	if (mic != on) {
		mic = on;
		radio_imbe_pcm_tx(on);
	}
}

void radio_m17_end(void)
{
	if (mem == NULL)
		return;
	m17_engine_end(&mem->eng);	// the provider calls nothing after its close
	mic_set(false);
	imbeVoiceEnd();
	mem = NULL;
}

bool radio_m17_running(void)
{
	return mem != NULL;
}

void radio_m17_apply(const channel_t *ch, uint16_t number)
{
	m17_engine_cfg_t cfg;

	if (mem != NULL && m17_engine_tx_state(&mem->eng) != AIR_TX_IDLE)
		return;
	take(ch, number);
	if (mem == NULL)
		return;
	params(&cfg);
	m17_engine_set(&mem->eng, &cfg);
}

static void count(const m17_engine_view_t *ev)
{
	const m17_call_stats_t *c = &mem->eng.rx.stats;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &mem->eng.av.session.stats);
	stats.late += c->late - call_base.late;
	stats.frames += c->frames - call_base.frames;
	stats.bad += c->bad - call_base.bad;
	stats.lost += c->lost - call_base.lost;
	stats.lsf_fail += c->lsf_fail - call_base.lsf_fail;
	stats.timeouts += c->timeouts - call_base.timeouts;
	stats.fec_bits += c->fec_bits - call_base.fec_bits;
	call_base = *c;
}

bool radio_m17_poll(radio_m17_view_t *v)
{
	radio_m17_view_t n = *v;	// the last call heard stays
	m17_lsf_t l;

	n.flags = identity(&l);
	n.tx = AIR_TX_IDLE;
	n.rx_can = now.rx_can;
	n.tx_can = now.tx_can;
	n.fit = (uint16_t)radio_m17_fit();
	set_text(n.talk, talk());
	if (mem != NULL) {
		m17_engine_view_t ev;

		imbeVoicePoll();	// a stream that did not start is started again
		m17_engine_view(&mem->eng, &ev);
		count(&ev);
		n.flags |= RADIO_M17_ON;
		n.tx = ev.tx;
		if (ev.rx_active) {
			n.flags |= RADIO_M17_RX;
			if (ev.rx_played)
				n.flags |= RADIO_M17_PLAYED;
			if (ev.rx.late)
				n.flags |= RADIO_M17_LATE;
			if (!ev.rx.playable)
				n.flags |= RADIO_M17_NOT_VOICE;
		}
		if (ev.rx_calls != 0) {
			m17_parties_t who;

			n.can = m17_type_can(ev.rx.lsf.type);
			memset(n.src, 0, sizeof n.src);
			memset(n.dst, 0, sizeof n.dst);
			memset(n.via, 0, sizeof n.via);
			memset(n.reflector, 0, sizeof n.reflector);
			m17_call_parties(&ev.rx.who, &who);
			(void)m17_addr_decode(who.caller, n.src);	// no text form: empty
			if (who.via != NULL)
				(void)m17_addr_decode(who.via, n.via);
			if (who.reflector != NULL)
				(void)m17_addr_decode(who.reflector, n.reflector);
			(void)m17_addr_decode(ev.rx.lsf.dst, n.dst);
		}
	}
	bool changed = memcmp(&n, v, sizeof n) != 0;

	*v = n;
	return changed;
}

// ── Transmit (radio_air.h) ──
// Nor without a PCM stream: there is no microphone to encode
static bool m17_no_tx(void)
{
	return mem != NULL && ((mem->eng.av.session.fit & AIR_FIT_TX) == 0 || (board.audio == NULL && !radio_imbe_pcm_modem()));
}

static bool m17_tx_prepare(void)
{
	if (mem == NULL || !m17_engine_tx_prepare(&mem->eng))
		return false;
	// The encoder runs from here: the preamble and link setup frame are 80 ms of air, a stream frame's voice is 40
	radio_imbe_tx(true, 0);
	mic_set(true);
	return true;
}

static bool m17_tx_go(void)
{
	return mem != NULL && m17_engine_tx_go(&mem->eng);
}

static void m17_tx_stop(void)
{
	if (mem != NULL) {
		// The engine first: from then on it asks for what is encoded already (v_tx_last), not for more
		m17_engine_tx_stop(&mem->eng);
		radio_imbe_tx(false, 0);
	}
}

static void m17_tx_abort(void)
{
	if (mem != NULL) {
		radio_imbe_tx(false, 0);
		m17_engine_tx_abort(&mem->eng);
	}
}

static uint8_t m17_tx_state(void)
{
	return mem != NULL ? (uint8_t)m17_engine_tx_state(&mem->eng) : (uint8_t)AIR_TX_IDLE;
}

static void m17_tx_clear(void)
{
	if (mem != NULL) {
		radio_imbe_tx(false, 0);
		m17_engine_tx_clear(&mem->eng);
		mic_set(false);		// the board's tx_off has run
	}
}

static bool m17_tx_failed(void)
{
	return mem != NULL && m17_engine_tx_failed(&mem->eng);
}

const radio_air_ops_t radio_m17_air = {
	radio_m17_running, m17_no_tx, m17_tx_prepare, m17_tx_go, m17_tx_stop, m17_tx_abort, m17_tx_state, m17_tx_clear,
	m17_tx_failed,
};

void radio_m17_stats(radio_m17_stats_t *out)
{
	*out = stats;
}

void radio_m17_reset_stats(void)
{
	memset(&stats, 0, sizeof stats);
}
#endif	// CONFIG_M17
