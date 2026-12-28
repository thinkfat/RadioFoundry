// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 voice on a channel (docs/spec/m17.md 9): the call layer (m17_call.h) on the shared voice engine (air_voice.h),
// which calls play, and what a transmission says of itself. No RTOS or board call. Threads as air_session.h: the
// receive hooks and tx_voice in the provider's task, the rest in the radio core's
#ifndef RFOUNDRY_M17_ENGINE_H
#define RFOUNDRY_M17_ENGINE_H

#include "../air/air_voice.h"
#include "m17_call.h"

#define M17_CAN_ANY	0xFF	// rx_can: every channel access number plays

typedef struct {
	m17_lsf_t tx;			// a transmission's link setup data: type, both addresses
	bool tx_inhibit;		// no valid source or destination: nothing is sent
	uint8_t rx_can;			// the channel access number that plays, 0 to 15, or M17_CAN_ANY
	const uint8_t *silence;		// a Codec 2 3200 frame of silence
} m17_engine_cfg_t;

typedef struct {
	// The call that plays: started, its META changed, two frames of voice (NULL: lost), ended
	void (*rx_start)(const m17_call_t *call, void *ctx);
	void (*rx_update)(const m17_call_t *call, void *ctx);
	void (*rx_voice)(const uint8_t *data, void *ctx);
	void (*rx_end)(void *ctx);
	// The encoder's next frame; false: none ready. NULL: no encoder, silence is sent
	bool (*tx_voice)(uint8_t v[M17_VOICE_BYTES], void *ctx);
	// After m17_engine_tx_stop: a frame encoded before it; false: none left. NULL: the over ends without them
	bool (*tx_last)(uint8_t v[M17_VOICE_BYTES], void *ctx);
} m17_engine_hooks_t;

typedef struct {
	bool rx_active, rx_played;
	uint8_t tx;			// air_tx_state_t
	uint32_t rx_calls, tx_calls, tx_filler;
	m17_call_t rx;			// the call heard now, or the last one
} m17_engine_view_t;

typedef struct {
	air_voice_t av;			// first (air_voice.h)
	m17_engine_cfg_t cfg;
	m17_engine_hooks_t hooks;
	void *ctx;
	m17_call_t heard;
	m17_call_rx_t rx;
	m17_call_tx_t tx;
	uint8_t frame[M17_FRAME_BYTES];
	int8_t soft[M17_FRAME_SYMS];
} m17_engine_t;

static inline uint8_t m17_type_can(uint16_t type)
{
	return (uint8_t)(type >> M17_TYPE_CAN_POS & 15u);
}

uint32_t m17_engine_fit(const hal_air_t *air);
bool m17_engine_begin(m17_engine_t *e, const hal_air_t *air, const m17_engine_cfg_t *cfg,
		      const m17_engine_hooks_t *hooks, void *ctx);
void m17_engine_end(m17_engine_t *e);
void m17_engine_retuned(m17_engine_t *e);
// Not while transmitting
void m17_engine_set(m17_engine_t *e, const m17_engine_cfg_t *cfg);
// Transmit, as air_voice.h: prepare, hal_radio_t.tx(), go; stop or abort; at AIR_TX_DONE tx_off() and clear
bool m17_engine_tx_prepare(m17_engine_t *e);
bool m17_engine_tx_go(m17_engine_t *e);
void m17_engine_tx_stop(m17_engine_t *e);
void m17_engine_tx_abort(m17_engine_t *e);
air_tx_state_t m17_engine_tx_state(const m17_engine_t *e);
bool m17_engine_tx_failed(const m17_engine_t *e);
void m17_engine_tx_clear(m17_engine_t *e);
void m17_engine_view(const m17_engine_t *e, m17_engine_view_t *out);

#endif
