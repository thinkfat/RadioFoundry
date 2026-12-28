// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What runs while M17 is on, for the block the air modes share (radio_air_engine_mem)
#ifndef RADIO_M17_MEM_H
#define RADIO_M17_MEM_H

#include "codec2/codec2_voice.h"
#include "hal_dmr_modem.h"
#include "hal_traits.h"
#include "m17/m17_engine.h"

typedef struct {
	m17_engine_t eng;
	codec2_voice_mem_t voice;
#if RFOUNDRY_NO_PCM
	int16_t pcm[HAL_DMR_PCM_WORDS];	// the modem's PCM stream's block (radio_imbe.h)
#endif
} radio_m17_mem_t;

#endif
