// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef DEBUGLINK_CODEC2_BENCH_H
#define DEBUGLINK_CODEC2_BENCH_H

typedef enum {
	C2_RADIO_OTHER,
	C2_RADIO_REQUESTS,
	C2_RADIO_WATCH,
	C2_RADIO_TICK,
	C2_RADIO_POLL,
	C2_RADIO_PUBLISH,
	C2_RADIO_VOLUME,
	C2_RADIO_BATTERY,
	C2_RADIO_AUDIO,
	C2_RADIO_APRS,
	C2_RADIO_STATUS,
	C2_RADIO_RELOAD,
	C2_RADIO_BEEP,
	C2_RADIO_POSITION,
	C2_RADIO_RETUNE,
	C2_RADIO_SAVE,
	C2_RADIO_RSSI,
	C2_RADIO_RX,
	C2_RADIO_SCAN,
	C2_RADIO_ROAM,
	C2_RADIO_SQUELCH,
	C2_RADIO_OUTPUT,
} codec2_radio_phase_t;

#ifdef RFOUNDRY_CODEC2_BENCH
void debuglink_codec2_radio_phase(codec2_radio_phase_t phase);
#else
static inline void debuglink_codec2_radio_phase(codec2_radio_phase_t phase) { (void)phase; }
#endif

#endif
