// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef CODEC2_3200_H
#define CODEC2_3200_H

#include <stdbool.h>
#include <stdint.h>

enum {
	CODEC2_3200_BYTES = 8,
	CODEC2_3200_SAMPLES = 160,
	CODEC2_3200_SUBFRAME = 80,
	CODEC2_3200_LSPS = 10,
	CODEC2_3200_HISTORY = 320,
};

typedef struct {
	bool voiced[2];
	float pitch_hz;
	float energy;
	uint8_t energy_index;
	uint16_t lsp_hz[CODEC2_3200_LSPS];
} codec2_3200_params_t;

typedef struct {
	codec2_3200_params_t previous;
#if defined(CODEC2_3200_REFERENCE)
	float overlap[CODEC2_3200_SUBFRAME];
	float phase;
#else
	int32_t overlap[CODEC2_3200_SUBFRAME];
	uint32_t phase;
#endif
	uint32_t noise;
#if defined(RFOUNDRY_CODEC2_BENCH)
	uint32_t spectrum_us;
	uint32_t harmonics_us;
	uint32_t synthesis_us;
#endif
	bool started;
} codec2_3200_decoder_t;

typedef struct {
	int16_t history[CODEC2_3200_HISTORY];
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	uint32_t pitch_us, lpc_us, pack_us;
#endif
} codec2_3200_encoder_t;

// Pack pitch, linear prediction residual energy and LSPs. energy_index is set by unpack only.
void codec2_3200_pack(const codec2_3200_params_t *params, uint8_t frame[CODEC2_3200_BYTES]);
void codec2_3200_encoder_reset(codec2_3200_encoder_t *encoder);
void codec2_3200_encode(codec2_3200_encoder_t *encoder, const int16_t pcm[CODEC2_3200_SAMPLES],
		      uint8_t frame[CODEC2_3200_BYTES]);

void codec2_3200_unpack(const uint8_t frame[CODEC2_3200_BYTES], codec2_3200_params_t *params);
void codec2_3200_decoder_reset(codec2_3200_decoder_t *decoder);
void codec2_3200_decode(codec2_3200_decoder_t *decoder, const uint8_t frame[CODEC2_3200_BYTES],
		      int16_t pcm[CODEC2_3200_SAMPLES]);

#endif
