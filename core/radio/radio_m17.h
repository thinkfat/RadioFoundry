// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 on a channel, the radio core's side (docs/spec/m17.md 9): the engine (core/m17/m17_engine.h) and the Codec 2
// voice path on the memory they run in, who we are and whom we call, and a compact view for the radio view.
// radio_sm.c decides when M17 runs and keys the transmitter (radio_air.h); nothing here keys it.
//
// The settings are RAM only, for the VFO or a channel whose mode was changed to M17 for now (radio_req_m17_settings).
#ifndef RADIO_M17_H
#define RADIO_M17_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "radio/radio_air.h"

#define RADIO_M17_ADDR_LEN	9	// an address as text: a callsign, "@ALL", or '#' and up to eight characters
#define RADIO_M17_CAN_MAX	15
#define RADIO_M17_CAN_ANY	0xFF

typedef struct {
	char callsign[RADIO_M17_ADDR_LEN + 1];	// ours; "" none: nothing is sent
	char dst[RADIO_M17_ADDR_LEN + 1];	// whom PTT calls; "" is "@ALL"
	uint8_t rx_can;				// the channel access number that plays, or RADIO_M17_CAN_ANY
	uint8_t tx_can;				// ... that is sent
} radio_m17_settings_t;

// view flags
#define RADIO_M17_ON		0x01u	// the engine runs on this channel
#define RADIO_M17_RX		0x02u	// a call is being received
#define RADIO_M17_PLAYED	0x04u	// ... and its voice plays (our access number, voice we can decode)
#define RADIO_M17_LATE		0x08u	// ... was entered without its link setup frame
#define RADIO_M17_NOT_VOICE	0x10u	// ... carries something we can't play (data, encryption, half-rate voice)
#define RADIO_M17_NO_CALL	0x20u	// PTT is refused: no valid callsign of ours is set
#define RADIO_M17_NO_DST	0x40u	// PTT is refused: the destination set has no address

// The radio view's part (radio_view_t.m17): the call heard now, or the last one
typedef struct {
	uint8_t flags;		// RADIO_M17_*
	uint8_t tx;		// air_tx_state_t of the engine
	uint8_t can;		// the call's channel access number
	uint8_t rx_can, tx_can;	// the settings'
	uint16_t fit;		// what the board's provider gives M17 (AIR_FIT_*), 0: nothing
	char src[RADIO_M17_ADDR_LEN + 1], dst[RADIO_M17_ADDR_LEN + 1];
	char talk[RADIO_M17_ADDR_LEN + 1];	// whom PTT calls
} radio_m17_view_t;

// Counters for the debug link (any task reads them; the radio task writes them while M17 runs)
typedef struct {
	radio_air_counts_t air;
	uint32_t begins, begin_fails;
	uint32_t late, frames, bad, lost, lsf_fail, timeouts, fec_bits;	// m17_call_stats_t
} radio_m17_stats_t;

void radio_m17_init(void);
void radio_m17_settings(radio_m17_settings_t *out);
void radio_m17_set_settings(const radio_m17_settings_t *s);
uint32_t radio_m17_fit(void);
bool radio_m17_fits(void);
bool radio_m17_begin(void);
void radio_m17_end(void);
bool radio_m17_running(void);
// The settings into a running engine (not while transmitting)
void radio_m17_apply(void);
// Every tick. True when the view changed
bool radio_m17_poll(radio_m17_view_t *v);
extern const radio_air_ops_t radio_m17_air;
void radio_m17_stats(radio_m17_stats_t *out);
void radio_m17_reset_stats(void);

#endif
