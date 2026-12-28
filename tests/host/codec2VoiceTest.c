// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codec 2 on the voice path (core/codec2/codec2_voice.c behind core/imbe/imbeVoice.c): frames in as M17 brings them,
// two at a time, played as the codec alone decodes them; lost frames fade, then silence; a microphone block a frame.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2/codec2_voice.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool f_start(audio_block_cb_t cb, void *ctx) { (void)cb; (void)ctx; return true; }
static void f_stop(void) { }
static const hal_audio_t audio = { .start = f_start, .stop = f_stop };

#define N	40
static codec2_voice_mem_t mem;
static codec2_3200_encoder_t enc;
static codec2_3200_decoder_t dec;
static uint8_t frames[N][CODEC2_3200_BYTES];

// A buzz whose pitch and level move, so that every frame differs
static void mic_block(int16_t pcm[CODEC2_3200_SAMPLES], unsigned k)
{
	static unsigned phase;

	for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++) {
		phase = (phase + 1) % (50 + k);
		pcm[i] = (int16_t)((int)(4000 + 100 * k) * ((int)phase - 25) / 25);
	}
}

static int peak(const int16_t *pcm)
{
	int p = 0;

	for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++)
		p = abs(pcm[i]) > p ? abs(pcm[i]) : p;
	return p;
}

static void test_tx(void)
{
	int16_t mic[CODEC2_3200_SAMPLES], spk[CODEC2_3200_SAMPLES];
	uint8_t f[CODEC2_3200_BYTES];

	codec2_3200_encoder_reset(&enc);
	codec2_voice_begin(&mem, 2, IMBE_VOICE_TX_QUEUE);
	imbeVoiceTx(true);
	CHECK(!imbeVoiceTxNext(f), "a frame before any block");
	for (unsigned k = 0; k < N; k++) {
		mic_block(mic, k);
		codec2_3200_encode(&enc, mic, frames[k]);
		imbeVoiceAudioBlock(mic, spk, NULL);
		CHECK(peak(spk) == 0, "the speaker plays while transmitting");
		CHECK(imbeVoiceTxNext(f) && !memcmp(f, frames[k], sizeof f), "frame %u differs from the encoder's", k);
	}
	memset(mic, 0, sizeof mic);
	imbeVoiceTx(false);
	imbeVoiceAudioBlock(mic, spk, NULL);
	imbeVoiceTx(true);
	imbeVoiceAudioBlock(mic, spk, NULL);
	CHECK(imbeVoiceTxNext(f) && !memcmp(f, codec2_silence, sizeof f), "silence is not the silence frame");
	imbeVoiceTx(false);
	imbeVoiceEnd();
}

// The first frames of a transmission are held back until enough are queued, then none is missing
static void test_hold(void)
{
	int16_t mic[CODEC2_3200_SAMPLES] = { 0 }, spk[CODEC2_3200_SAMPLES];
	uint8_t f[CODEC2_3200_BYTES];

	codec2_voice_begin(&mem, 2, IMBE_VOICE_TX_QUEUE);
	imbeVoiceTxHold(4);
	for (unsigned over = 0; over < 2; over++) {
		imbeVoiceTx(true);
		for (unsigned k = 0; k < 4; k++) {
			CHECK(!imbeVoiceTxNext(f), "a frame with %u queued", k);
			imbeVoiceAudioBlock(mic, spk, NULL);
		}
		for (unsigned k = 0; k < 4; k++)
			CHECK(imbeVoiceTxNext(f), "held frame %u", k);
		CHECK(!imbeVoiceTxNext(f), "a frame too many");
		imbeVoiceAudioBlock(mic, spk, NULL);
		CHECK(imbeVoiceTxNext(f), "held again in the same over");
		imbeVoiceTx(false);
	}
	imbeVoiceEnd();
}

static void test_rx(void)
{
	int16_t mic[CODEC2_3200_SAMPLES] = { 0 }, spk[CODEC2_3200_SAMPLES], want[CODEC2_3200_SAMPLES];
	imbe_voice_stats_t s;
	int full = 0;

	imbeVoiceResetStats();
	codec2_3200_decoder_reset(&dec);
	codec2_voice_begin(&mem, 2, IMBE_VOICE_TX_QUEUE);
	imbeVoiceRxStart();
	imbeVoiceRxFrame(frames[0], 0);
	imbeVoiceRxFrame(frames[1], 0);
	for (unsigned i = 0; i < IMBE_VOICE_LEAD; i++)
		imbeVoiceAudioBlock(mic, spk, NULL);
	for (unsigned k = 0; k < N; k++) {
		if (k % 2 == 0 && k + 2 < N) {
			imbeVoiceRxFrame(frames[k + 2], 0);
			imbeVoiceRxFrame(frames[k + 3], 0);
		}
		imbeVoiceAudioBlock(mic, spk, NULL);
		codec2_3200_decode(&dec, frames[k], want);
		CHECK(!memcmp(spk, want, sizeof want), "block %u differs from the decoder's", k);
		full = peak(spk);
	}
	CHECK(full > 500, "speech at %d", full);
	// Lost frames: each quieter than the one before, then silence
	for (unsigned i = 1; i <= CODEC2_VOICE_REPEAT_MAX + 2; i++) {
		imbeVoiceRxFrame(codec2_silence, IMBE_ERRS_LOST);
		imbeVoiceAudioBlock(mic, spk, NULL);
		if (i <= CODEC2_VOICE_REPEAT_MAX)
			CHECK(peak(spk) > 0 && peak(spk) < full, "lost frame %u at %d after %d", i, peak(spk), full);
		else
			CHECK(peak(spk) == 0, "lost frame %u is not silent", i);
		full = peak(spk);
	}
	imbeVoiceRxFrame(frames[5], 0);
	imbeVoiceAudioBlock(mic, spk, NULL);
	CHECK(peak(spk) > 500, "no speech after the gap");
	imbeVoiceGetStats(&s);
	CHECK(s.rx_frames == N + 1 && s.rx_underruns == 0 && s.rx_concealed == CODEC2_VOICE_REPEAT_MAX + 2, "%u frames, %u late, %u concealed",
	      (unsigned)s.rx_frames, (unsigned)s.rx_underruns, (unsigned)s.rx_concealed);
	// A call that begins with lost frames has nothing to repeat
	imbeVoiceRxEnd();
	imbeVoiceAudioBlock(mic, spk, NULL);
	imbeVoiceRxStart();
	for (unsigned i = 0; i < IMBE_VOICE_LEAD + 2; i++) {
		imbeVoiceRxFrame(codec2_silence, IMBE_ERRS_LOST);
		imbeVoiceAudioBlock(mic, spk, NULL);
		CHECK(peak(spk) == 0, "sound from nothing");
	}
	imbeVoiceEnd();
}

int main(void)
{
	imbeVoiceInit(&audio);
	test_tx();
	test_hold();
	test_rx();
	printf("codec2VoiceTest: %d checks, %d failed; %zu bytes\n", checks, failures, sizeof mem);
	return failures != 0;
}
