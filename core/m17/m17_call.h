// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An M17 voice call (docs/spec/m17.md 7) on the frames of m17.h: on receive, the framer's table for the mode, and its
// frames become a call with its link setup data and one voice callback per 40 ms; on transmit, the frames are built
// and released as the voice comes. No RTOS or board call: the host tests run all of it.
#ifndef RFOUNDRY_M17_CALL_H
#define RFOUNDRY_M17_CALL_H

#include "m17.h"
#include "../air/air_framer.h"

#define M17_FRAME_US		40000u
#define M17_VOICE_BYTES		8	// a Codec 2 3200 frame, 20 ms: two in a stream frame

// ── Receive ──
typedef struct {
	m17_lsf_t lsf;
	m17_lsf_t who;		// for m17_call_parties: the last link setup data that named an originator, else lsf
	bool late;		// joined after its link setup frame
	bool playable;		// voice we can decode, in the clear: only then the voice callback runs
	int16_t rssi_dbm;	// 0 unknown
} m17_call_t;

// Who a call is from. A repeater or gateway puts its own callsign in the source field and, in META, who it relays and
// for reflector traffic the reflector. Each points into l, or is NULL
typedef struct {
	const uint8_t *caller;		// the station that speaks, as far as the call says
	const uint8_t *via;		// the repeater or gateway that relays it
	const uint8_t *reflector;
} m17_parties_t;

void m17_call_parties(const m17_lsf_t *l, m17_parties_t *out);

typedef struct {
	// A call begins once its link setup data is known (a late entry takes six frames), changes its META, ends
	void (*start)(const m17_call_t *call, void *ctx);
	void (*update)(const m17_call_t *call, void *ctx);
	// Every 40 ms of a playable call: two voice frames, or NULL when they were lost
	void (*voice)(const uint8_t *data, void *ctx);
	void (*end)(void *ctx);
} m17_call_sink_t;

typedef struct {
	uint32_t calls, late, packets;	// packets: link setup frames of packet mode, which is not received
	uint32_t frames;		// stream frames
	uint32_t bad;			// of them, contents lost
	uint32_t lost;			// periods without a frame
	uint32_t lsf_fail;		// link setup frames whose CRC failed
	uint32_t jumps;			// frame numbers other than the next
	uint32_t timeouts;		// streams that ended without their last frame
	uint32_t fec_bits;		// bits corrected in good frames
} m17_call_stats_t;

typedef struct {
	const m17_call_sink_t *sink;
	void *ctx;
	m17_call_t call;
	m17_call_stats_t stats;
	uint8_t raw[M17_LSF_BYTES];	// the call's link setup data as received
	bool stream;			// a stream is being followed ...
	bool active;			// ... and the sink knows its call
	bool held;			// the framer's lock has proved to be a stream: later frames need no proof
	bool fn_known;
	uint8_t missed;			// periods in a row without a stream sync
	uint16_t next_fn;
	uint32_t t_next;		// when the next frame starts, the provider's clock
	uint8_t kind;			// what the head hook made of the frame in hand
	int errs;
	uint8_t lsf[M17_LSF_BYTES];
	m17_stream_t s;
	m17_lich_t lich;
	m17_fec_work_t work;
} m17_call_rx_t;

// For air_framer_init, with the m17_call_rx_t as its context and a buffer of M17_FRAME_SYMS
extern const air_mode_t m17_air_mode;

void m17_call_rx_init(m17_call_rx_t *c, const m17_call_sink_t *sink, void *ctx);

// ── Transmit ──
typedef struct {
	uint8_t lsf[M17_LSF_BYTES];
	uint8_t frame[M17_FRAME_BYTES];
	uint8_t state;
	uint8_t nvoice;			// voice frames in hand for the frame being filled
	uint8_t voice[M17_STREAM_BYTES];
	uint8_t silence[M17_VOICE_BYTES];
	bool ending;
	bool frame_last;		// the frame in hand carries the last frame's mark
	uint8_t chunk;			// the next frame's LICH chunk
	uint16_t fn;			// the next frame's number
	uint16_t ready, sent;		// symbols of the frame: that may go out, that went
} m17_call_tx_t;

// l.type is sent as given (M17_TYPE_VOICE_CLEAR and a channel access number for plain voice)
#define M17_TYPE_VOICE_CLEAR	(M17_TYPE_STREAM | M17_DATA_VOICE << M17_TYPE_DATA_POS)
void m17_call_tx_begin(m17_call_tx_t *t, const m17_lsf_t *l);
// Symbols that may go out now, starting at *first of m17_call_tx_syms
uint16_t m17_call_tx_ready(const m17_call_tx_t *t, uint16_t *first);
const uint8_t *m17_call_tx_syms(const m17_call_tx_t *t);
void m17_call_tx_sent(m17_call_tx_t *t, uint16_t n);
// One voice frame. False when it isn't wanted now: the frame before it is still going out
bool m17_call_tx_wants_voice(const m17_call_tx_t *t);
bool m17_call_tx_voice(m17_call_tx_t *t, const uint8_t v[M17_VOICE_BYTES]);
// No more voice: a frame marked as the last goes out, filled up with silence (a coded silent frame), then the end
// marker
void m17_call_tx_end(m17_call_tx_t *t, const uint8_t silence[M17_VOICE_BYTES]);
bool m17_call_tx_done(const m17_call_tx_t *t);

#endif
