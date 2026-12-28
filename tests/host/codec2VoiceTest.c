// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Codec 2 on the voice path (core/codec2/codec2_voice.c behind core/imbe/imbeVoice.c): frames in as M17 brings them,
// two at a time, played as the codec alone decodes them; lost frames fade, then silence; a microphone block a frame.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2/codec2_voice.h"
#include "dsp/miclimit.h"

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

// The voice path's removal of the microphone's offset
static int32_t dc;
static void level(int16_t pcm[CODEC2_3200_SAMPLES])
{
	for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++) {
		int32_t x = pcm[i], y = x - (dc >> 8);

		dc += (x * 256 - dc) >> 5;
		pcm[i] = (int16_t)y;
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

// The codec's own gain on top of the mic gain, the start muted, and what was encoded before the operator let go
static void test_mic_and_last(void)
{
	int16_t mic[CODEC2_3200_SAMPLES], spk[CODEC2_3200_SAMPLES], loud[CODEC2_3200_SAMPLES], level_buf[CODEC2_3200_SAMPLES];
	uint8_t f[CODEC2_3200_BYTES], want[8][CODEC2_3200_BYTES];
	miclimit_t lim;
	imbe_voice_stats_t s;

	imbeVoiceSetMicGainQ8(miclimit_db_q8(6));
	codec2_voice_begin(&mem, 2, IMBE_VOICE_TX_QUEUE);
	imbeVoiceTxHold(4);
	imbeVoiceTxMic(miclimit_db_q8(6), 2);
	for (unsigned over = 0; over < 2; over++) {
		const uint16_t gain = (uint16_t)(511u * 511u / 256u);	// 6 dB twice

		codec2_3200_encoder_reset(&enc);
		miclimit_reset(&lim, gain);
		dc = 0;
		imbeVoiceTx(true);
		for (unsigned k = 0; k < 3; k++) {
			mic_block(mic, 0);
			for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++)
				mic[i] = (int16_t)(mic[i] + 4200);
			memcpy(level_buf, mic, sizeof level_buf);
			level(level_buf);
			memset(loud, 0, sizeof loud);
			if (k >= 2)
				miclimit_block(&lim, gain, level_buf, loud, CODEC2_3200_SAMPLES);
			codec2_3200_encode(&enc, loud, want[k]);
			imbeVoiceAudioBlock(mic, spk, NULL);
			CHECK(!imbeVoiceTxNext(f), "handed out under the hold");
		}
		// Asked for before the end is known to the voice path (over 0), or after
		for (unsigned k = 0; k < 3; k++) {
			if (k == over)
				imbeVoiceTx(false);
			CHECK(imbeVoiceTxLast(f) && !memcmp(f, want[k], sizeof f), "over %u, frame %u at the end", over, k);
		}
		CHECK(!imbeVoiceTxLast(f) && !imbeVoiceTxNext(f), "a frame too many");
	}
	imbeVoiceGetStats(&s);
	CHECK(s.tx_mic_peak > 15000 && s.tx_mic_peak <= MICLIMIT_CEILING, "peak %u of 4000 x 4", (unsigned)s.tx_mic_peak);
	// A quiet microphone on a large offset: nothing of it is heard, at the start or later
	imbeVoiceTxHold(0);
	imbeVoiceResetStats();
	imbeVoiceTx(true);
	for (unsigned k = 0; k < 10; k++) {
		for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++)
			mic[i] = (int16_t)(4200 + (int)(i % 7) - 3);
		imbeVoiceAudioBlock(mic, spk, NULL);
	}
	imbeVoiceTx(false);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_mic_peak > 0 && s.tx_mic_peak < 40, "peak %u of an offset", (unsigned)s.tx_mic_peak);
	mic_block(mic, 0);
	// The gain, the mute and the offset's removal are this codec's only: the next begin has none
	codec2_voice_begin(&mem, 2, IMBE_VOICE_TX_QUEUE);
	imbeVoiceResetStats();
	imbeVoiceTx(true);
	imbeVoiceAudioBlock(mic, spk, NULL);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_mic_peak > 7000 && s.tx_mic_peak < 8500, "peak %u of 4000 x 2", (unsigned)s.tx_mic_peak);
	imbeVoiceTx(false);
	imbeVoiceEnd();
	imbeVoiceSetMicGainQ8(MICLIMIT_UNITY);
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
	test_mic_and_last();
	test_rx();
	printf("codec2VoiceTest: %d checks, %d failed; %zu bytes\n", checks, failures, sizeof mem);
	return failures != 0;
}
