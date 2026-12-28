// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codec 2 3200 behind the voice path (codec2_voice.h)
#include "config.h"
#if CONFIG_M17	// the whole file
#include "codec2_voice.h"

#include <string.h>

_Static_assert(CODEC2_3200_BYTES <= IMBE_BYTES && CODEC2_3200_SAMPLES == AUDIO_BLOCK_SAMPLES, "a frame a block");

const uint8_t codec2_silence[CODEC2_3200_BYTES] = { 0x00, 0x01, 0x2B, 0x4B, 0xDE, 0xE5, 0xAD, 0x2B };

static codec2_voice_mem_t *m;		// set before the voice path starts

static void dec_init(void)
{
	codec2_3200_decoder_reset(&m->dec);
	m->have = false;
	m->bad = 0;
}

static int dec(const uint8_t *frame, uint8_t errs, int16_t *pcm)
{
	if (!IMBE_ERRS_REPEAT(errs)) {
		memcpy(m->last, frame, sizeof m->last);
		m->have = true;
		m->bad = 0;
		codec2_3200_decode(&m->dec, frame, pcm);
		return 0;
	}
	if (m->bad < UINT8_MAX)
		m->bad++;
	if (!m->have || m->bad > CODEC2_VOICE_REPEAT_MAX) {
		memset(pcm, 0, CODEC2_3200_SAMPLES * sizeof *pcm);
		return m->bad;
	}
	// Half the level each time: a frame held at full level buzzes
	codec2_3200_decode(&m->dec, m->last, pcm);
	for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++)
		pcm[i] = (int16_t)(pcm[i] / (1 << m->bad));
	return m->bad;
}

static void enc_init(void)
{
	codec2_3200_encoder_reset(&m->enc);
}

static void enc(const int16_t *pcm, uint8_t *frame)
{
	codec2_3200_encode(&m->enc, pcm, frame);
}

static const voice_codec_t codec = { CODEC2_3200_BYTES, codec2_silence, dec_init, dec, enc_init, enc };

void codec2_voice_begin(codec2_voice_mem_t *mem, uint8_t prime, uint8_t tx_depth)
{
	m = mem;
	imbeVoiceBeginCodec(&codec, &mem->qs, prime, tx_depth);
}
#endif	// CONFIG_M17
