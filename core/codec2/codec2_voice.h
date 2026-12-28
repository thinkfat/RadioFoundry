// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codec 2 3200 behind the voice path (core/imbe/imbeVoice.h): its codec table, on the caller's memory, with lost frames
// concealed.
#ifndef RFOUNDRY_CODEC2_VOICE_H
#define RFOUNDRY_CODEC2_VOICE_H

#include "codec2_3200.h"
#include "imbe/imbeVoice.h"

#define CODEC2_VOICE_REPEAT_MAX	3	// lost frames in a row the last good one is repeated for, fading; then silence

typedef struct {
	imbe_voice_queues_t qs;
	codec2_3200_decoder_t dec;
	codec2_3200_encoder_t enc;
	uint8_t last[CODEC2_3200_BYTES];	// the last good frame
	bool have;
	uint8_t bad;				// frames in a row without a good one (saturates)
} codec2_voice_mem_t;

extern const uint8_t codec2_silence[CODEC2_3200_BYTES];		// what the encoder makes of silence

// imbeVoiceBeginCodec with it
void codec2_voice_begin(codec2_voice_mem_t *mem, uint8_t prime, uint8_t tx_depth);

#endif
