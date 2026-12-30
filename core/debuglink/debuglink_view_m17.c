// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The m17 section: M17 on the channel (docs/spec/m17.md 9, core/radio/radio_m17.h): the call heard, the settings, what
// the board's provider gives M17, the engine's and the voice path's counters. "m17.built=0" without CONFIG_M17
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_M17
#include "radio/radio_m17.h"
#include "imbe/imbeVoice.h"
#endif

void debuglink_view_m17(const radio_view_t *v, dl_text_t *t)
{
#if CONFIG_M17
	const radio_m17_view_t *m = &v->m17;
	radio_m17_settings_t s;
	radio_m17_stats_t c;
	imbe_voice_stats_t iv;
	char own[RADIO_M17_ADDR_LEN + 1];

	// The call heard now, or the last one (on=0: the engine is not running on this channel)
	dl_text(t, "m17.built=1\nm17.on=%u\nm17.rx=%u\nm17.played=%u\nm17.late=%u\nm17.not_voice=%u\n",
		(m->flags & RADIO_M17_ON) != 0, (m->flags & RADIO_M17_RX) != 0, (m->flags & RADIO_M17_PLAYED) != 0,
		(m->flags & RADIO_M17_LATE) != 0, (m->flags & RADIO_M17_NOT_VOICE) != 0);
	dl_text(t, "m17.src=%s\nm17.dst=%s\nm17.can=%u\nm17.tx=%u\nm17.deny=%u\n", m->src, m->dst, m->can, m->tx,
		v->tx_deny);
	dl_text(t, "m17.via=%s\nm17.reflector=%s\n", m->via, m->reflector);
	// Why PTT would be refused; the channel's in force: our callsign, whom PTT calls, the access numbers; then the
	// settings (the VFO's, and a callsign set in place of the codeplug's)
	radio_m17_callsign(own);
	dl_text(t, "m17.own=%s\nm17.can_rx=%u\nm17.can_tx=%u\n", own, m->rx_can, m->tx_can);
	dl_text(t, "m17.no_call=%u\nm17.no_dst=%u\nm17.talk=%s\n", (m->flags & RADIO_M17_NO_CALL) != 0,
		(m->flags & RADIO_M17_NO_DST) != 0, m->talk);
	radio_m17_settings(&s);
	dl_text(t, "m17.callsign=%s\nm17.tx_dst=%s\nm17.rx_can=%u\nm17.tx_can=%u\n", s.callsign, s.dst, s.rx_can, s.tx_can);
	// What the board's provider gives M17 (AIR_FIT_*: 1 receive, 2 transmit, 4 soft values, 8 its own pulse, not
	// M17's, 32768 untested)
	dl_text(t, "m17.fit=%u\n", (unsigned)radio_m17_fit());
	radio_m17_stats(&c);
	dl_text(t, "m17.begins=%u\nm17.begin_fails=%u\nm17.rx_calls=%u\nm17.tx_calls=%u\nm17.tx_filler=%u\n",
		(unsigned)c.begins, (unsigned)c.begin_fails, (unsigned)c.air.rx_calls, (unsigned)c.air.tx_calls,
		(unsigned)c.air.tx_filler);
	dl_text(t, "m17.tx_underruns=%u\nm17.tx_syms=%u\nm17.tx_failed=%u\nm17.rx_chunks=%u\n", (unsigned)c.air.tx_underruns,
		(unsigned)c.air.tx_syms, (unsigned)c.air.tx_failed, (unsigned)c.air.rx_chunks);
	dl_text(t, "m17.frames=%u\nm17.bad=%u\nm17.lost=%u\nm17.lsf_fail=%u\nm17.timeouts=%u\nm17.fec_bits=%u\n",
		(unsigned)c.frames, (unsigned)c.bad, (unsigned)c.lost, (unsigned)c.lsf_fail, (unsigned)c.timeouts,
		(unsigned)c.fec_bits);
	// The voice path is shared with the full-rate codec's modes: these count whichever ran since the reset
	imbeVoiceGetStats(&iv);
	dl_text(t, "m17.v_frames=%u\nm17.v_concealed=%u\nm17.v_underruns=%u\nm17.v_overflows=%u\nm17.v_peak=%u\n",
		(unsigned)iv.rx_frames, (unsigned)iv.rx_concealed, (unsigned)iv.rx_underruns, (unsigned)iv.rx_overflows,
		(unsigned)iv.rx_peak);
	dl_text(t, "m17.v_tx_encoded=%u\nm17.v_tx_dropped=%u\nm17.v_mic_peak=%u\n", (unsigned)iv.tx_encoded,
		(unsigned)iv.tx_dropped, (unsigned)iv.tx_mic_peak);
#else
	(void)v;
	dl_text(t, "m17.built=0\n");
#endif
}

void debuglink_m17_reset(void)
{
#if CONFIG_M17
	radio_m17_reset_stats();
	imbeVoiceResetStats();
#endif
}
