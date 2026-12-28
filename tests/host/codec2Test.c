// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec2/codec2_3200.h"

static unsigned failures;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

// Frames 20 through 27 of tests/data/voice/test_transmission.pcm, encoded with the standalone FFmpeg reference.
// The RMS values are from decoding these frames with the same external tool in a fresh stream.
static const uint8_t speech[][CODEC2_3200_BYTES] = {
	{ 0xcc, 0xa1, 0x86, 0x12, 0x04, 0xd2, 0xae, 0x0d },
	{ 0xc4, 0x30, 0xa6, 0x32, 0x8c, 0xd3, 0xa2, 0x1d },
	{ 0xc4, 0x18, 0xa2, 0x33, 0xca, 0xc6, 0x6a, 0x10 },
	{ 0xc4, 0x00, 0xa1, 0x3b, 0x58, 0x57, 0x0e, 0x10 },
	{ 0xcd, 0x98, 0xe7, 0x0b, 0xda, 0x04, 0xd2, 0xb7 },
	{ 0xce, 0xe9, 0xa2, 0x2a, 0x18, 0x66, 0x96, 0x0b },
	{ 0xca, 0xd5, 0xe2, 0x2e, 0x9a, 0x72, 0xb6, 0x07 },
	{ 0xc8, 0xdd, 0xa6, 0x17, 0x54, 0x72, 0xb2, 0x25 },
};

static void test_unpack(void)
{
	codec2_3200_params_t params;
	static const uint8_t minimum[CODEC2_3200_BYTES] = { 0 };
	// Upper Gray indices: 0b1000000 for pitch and 0b10000 for each five-bit field.
	static const uint8_t maximum[CODEC2_3200_BYTES] = { 0x60, 0x42, 0x10, 0x84, 0x21, 0x08, 0x42, 0x10 };
	static const uint16_t speech_lsp[] = { 225, 350, 450, 1050, 1150, 1450, 1625, 1975, 2775, 3025 };

	codec2_3200_unpack(minimum, &params);
	CHECK(!params.voiced[0] && !params.voiced[1]);
	CHECK(params.pitch_hz == 50.0f);
	CHECK(fabsf(params.energy - 0.1f) < 0.00001f);
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		CHECK(params.lsp_hz[i] == 25u * (i + 1u));
	}

	codec2_3200_unpack(maximum, &params);
	CHECK(!params.voiced[0] && params.voiced[1]);
	CHECK(params.pitch_hz == 397.265625f);
	CHECK(fabsf(params.energy / 6978.30585f - 1.0f) < 0.00001f);
	static const uint16_t maximum_lsp[] = { 800, 1600, 2400, 3800, 5200, 6600, 7400, 8200, 9000, 9800 };
	CHECK(memcmp(params.lsp_hz, maximum_lsp, sizeof maximum_lsp) == 0);

	codec2_3200_unpack(speech[0], &params);
	CHECK(params.voiced[0] && params.voiced[1]);
	CHECK(params.pitch_hz == 96.484375f);
	CHECK(fabsf(params.energy / 22.06734f - 1.0f) < 0.00001f);
	CHECK(memcmp(params.lsp_hz, speech_lsp, sizeof speech_lsp) == 0);
}

static float rms(const int16_t *pcm)
{
	float power = 0.0f;
	for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++) {
		float sample = (float)pcm[i];
		power += sample * sample;
	}
	return sqrtf(power / CODEC2_3200_SAMPLES);
}

static void test_stream(void)
{
	codec2_3200_decoder_t decoder;
	int16_t pcm[CODEC2_3200_SAMPLES];
	int16_t first[CODEC2_3200_SAMPLES];
	static const float reference_rms[] = { 1067, 3046, 2028, 1755, 1837, 2951, 4473, 5350 };

	codec2_3200_decoder_reset(&decoder);
	for (unsigned i = 0; i < sizeof speech / sizeof speech[0]; i++) {
		codec2_3200_decode(&decoder, speech[i], pcm);
		if (i == 0) {
			memcpy(first, pcm, sizeof first);
			CHECK(pcm[0] == 0);
		} else {
			// Different excitation phases and postfilters yield different PCM.
			float ratio = rms(pcm) / reference_rms[i];
			CHECK(ratio > 0.6f && ratio < 1.4f);
		}
		for (unsigned j = 0; j < CODEC2_3200_SAMPLES; j++) {
			CHECK(pcm[j] != INT16_MIN && pcm[j] != INT16_MAX);
		}
	}
	codec2_3200_decoder_reset(&decoder);
	codec2_3200_decode(&decoder, speech[0], pcm);
	CHECK(memcmp(pcm, first, sizeof first) == 0);
}

static void test_pitch(void)
{
	codec2_3200_decoder_t decoder;
	int16_t pcm[CODEC2_3200_SAMPLES];
	int64_t one_period = 0, half_period = 0, power = 0;

	codec2_3200_decoder_reset(&decoder);
	codec2_3200_decode(&decoder, speech[0], pcm);
	codec2_3200_decode(&decoder, speech[0], pcm);
	// The frame's 96.48 Hz pitch corresponds to about 83 samples at 8 kHz.
	for (unsigned i = 83; i < CODEC2_3200_SAMPLES; i++) {
		one_period += (int32_t)pcm[i] * pcm[i - 83];
		half_period += (int32_t)pcm[i] * pcm[i - 41];
		power += (int32_t)pcm[i] * pcm[i];
	}
	CHECK(one_period > power / 2);
	CHECK(one_period > half_period);
}

static void test_damaged_frames(void)
{
	codec2_3200_decoder_t decoder;
	uint8_t frame[CODEC2_3200_BYTES];
	int16_t pcm[CODEC2_3200_SAMPLES];
	uint32_t noise = 92;

	codec2_3200_decoder_reset(&decoder);
	for (unsigned n = 0; n < 128; n++) {
		for (unsigned i = 0; i < sizeof frame; i++) {
			noise = 1664525u * noise + 1013904223u;
			frame[i] = (uint8_t)(noise >> 24);
		}
		codec2_3200_decode(&decoder, frame, pcm);
		for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
			CHECK(decoder.previous.lsp_hz[i] < 4000);
			CHECK(i == 0 || decoder.previous.lsp_hz[i] > decoder.previous.lsp_hz[i - 1]);
		}
#if defined(CODEC2_3200_REFERENCE)
		CHECK(isfinite(decoder.phase));
		for (unsigned i = 0; i < CODEC2_3200_SUBFRAME; i++) {
			CHECK(isfinite(decoder.overlap[i]));
		}
#endif
	}
}

static void check_lsp_range(const codec2_3200_params_t *params)
{
	CHECK(params->lsp_hz[0] >= 25);
	CHECK(params->lsp_hz[CODEC2_3200_LSPS - 1] <= 3975);
	for (unsigned i = 1; i < CODEC2_3200_LSPS; i++)
		CHECK(params->lsp_hz[i] >= params->lsp_hz[i - 1] + 25u);
}

static void test_pack(void)
{
	codec2_3200_params_t params;
	uint8_t frame[CODEC2_3200_BYTES];
	for (unsigned i = 0; i < sizeof speech / sizeof speech[0]; i++) {
		codec2_3200_unpack(speech[i], &params);
		codec2_3200_pack(&params, frame);
		CHECK(memcmp(frame, speech[i], sizeof frame) == 0);
	}

	params.pitch_hz = 420.0f;
	params.energy = 1e5f;
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++)
		params.lsp_hz[i] = 4500;
	codec2_3200_pack(&params, frame);
	codec2_3200_unpack(frame, &params);
	CHECK(params.pitch_hz == 397.265625f);
	CHECK(params.energy_index == 31);
	check_lsp_range(&params);
}

static void test_encode_tones(void)
{
	static const float tones[] = { 52.0f, 80.0f, 125.0f, 197.0f, 392.0f };
	codec2_3200_encoder_t encoder;
	uint8_t frame[CODEC2_3200_BYTES];
	int16_t pcm[CODEC2_3200_SAMPLES];

	for (unsigned i = 0; i < sizeof tones / sizeof tones[0]; i++) {
		codec2_3200_encoder_reset(&encoder);
		for (unsigned n = 0; n < 4; n++) {
			for (unsigned j = 0; j < CODEC2_3200_SAMPLES; j++) {
				float t = (float)(n * CODEC2_3200_SAMPLES + j);
				float phase = t * tones[i] * (6.28318530718f / 8000.0f);
				pcm[j] = (int16_t)(9000.0f * sinf(phase));
			}
			codec2_3200_encode(&encoder, pcm, frame);
		}
		codec2_3200_params_t params;
		codec2_3200_unpack(frame, &params);
		CHECK(params.voiced[0] && params.voiced[1]);
		CHECK(fabsf(params.pitch_hz - tones[i]) <= 3.0f);
		check_lsp_range(&params);
		CHECK(fabsf((float)params.lsp_hz[0] - tones[i]) < 40.0f);
	}
}

static void test_encoder_reset_and_noise(void)
{
	codec2_3200_encoder_t encoder;
	codec2_3200_params_t params;
	int16_t pcm[CODEC2_3200_SAMPLES] = { 0 };
	uint8_t frame[CODEC2_3200_BYTES], silence[CODEC2_3200_BYTES];
	uint32_t noise = 92;

	codec2_3200_encoder_reset(&encoder);
	codec2_3200_encode(&encoder, pcm, silence);
	codec2_3200_unpack(silence, &params);
	CHECK(!params.voiced[0] && !params.voiced[1]);
	CHECK(params.pitch_hz == 50.0f && params.energy_index == 0);
	check_lsp_range(&params);

	for (unsigned n = 0; n < 8; n++) {
		for (unsigned j = 0; j < CODEC2_3200_SAMPLES; j++) {
			noise = 1664525u * noise + 1013904223u;
			pcm[j] = (int16_t)((int32_t)(noise >> 16) - 32768);
		}
		codec2_3200_encode(&encoder, pcm, frame);
		codec2_3200_unpack(frame, &params);
		CHECK(!params.voiced[0] && !params.voiced[1]);
		CHECK(params.energy_index == 31);
		check_lsp_range(&params);
	}

	codec2_3200_encoder_reset(&encoder);
	memset(pcm, 0, sizeof pcm);
	codec2_3200_encode(&encoder, pcm, frame);
	CHECK(memcmp(frame, silence, sizeof frame) == 0);
}

#if !defined(CODEC2_3200_REFERENCE)
void codec2_3200_encode_reference(codec2_3200_encoder_t *encoder, const int16_t pcm[CODEC2_3200_SAMPLES],
				  uint8_t frame[CODEC2_3200_BYTES]);

// The fixed-point encoder against the floating-point one over a speech file, scaled by num / 16 plus an offset.
static void compare_speech(const char *path, int num, int offset)
{
	codec2_3200_encoder_t fixed, reference;
	int16_t pcm[CODEC2_3200_SAMPLES];
	unsigned frames = 0, same = 0, voicing = 0, pitch = 0, energy = 0, lsp = 0, voiced = 0;
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	if (f == NULL)
		return;
	codec2_3200_encoder_reset(&fixed);
	codec2_3200_encoder_reset(&reference);
	while (fread(pcm, sizeof pcm, 1, f) == 1) {
		uint8_t a[CODEC2_3200_BYTES], b[CODEC2_3200_BYTES];
		codec2_3200_params_t pa, pb;
		for (unsigned i = 0; i < CODEC2_3200_SAMPLES; i++) {
			int v = pcm[i] * num / 16 + offset;
			pcm[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		codec2_3200_encode(&fixed, pcm, a);
		codec2_3200_encode_reference(&reference, pcm, b);
		codec2_3200_unpack(a, &pa);
		codec2_3200_unpack(b, &pb);
		frames++;
		same += memcmp(a, b, sizeof a) == 0;
		voicing += pa.voiced[0] != pb.voiced[0] || pa.voiced[1] != pb.voiced[1];
		if (pa.voiced[1] && pb.voiced[1]) {
			voiced++;
			pitch += fabsf(pa.pitch_hz - pb.pitch_hz) > 3.0f;	// more than one step
		}
		energy += pa.energy_index > pb.energy_index + 1 || pb.energy_index > pa.energy_index + 1;
		for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
			if (abs((int)pa.lsp_hz[i] - (int)pb.lsp_hz[i]) > 50) {
				lsp++;
				break;
			}
		}
	}
	fclose(f);
	printf("%s x%d/16 %+d: %u frames (%u voiced), %u identical; off: voicing %u, pitch %u, energy %u, LSP %u\n",
	       path, num, offset, frames, voiced, same, voicing, pitch, energy, lsp);
	CHECK(frames > 100 && voiced > 20);
	CHECK(voicing * 50 <= frames && pitch * 50 <= frames);
	CHECK(energy * 50 <= frames && lsp * 50 <= frames);
}

static void test_encoder_against_reference(void)
{
	static const char *const files[] = { "../data/voice/test_transmission.pcm",
					     "../data/voice/ten_second_countdown.pcm" };
	for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
		compare_speech(files[i], 16, 0);
		compare_speech(files[i], 1, 0);
		compare_speech(files[i], 64, 0);	// clipped
		compare_speech(files[i], 8, 3000);	// microphone offset
	}
}
#endif

int main(void)
{
	test_unpack();
	test_pack();
	test_encode_tones();
	test_encoder_reset_and_noise();
#if !defined(CODEC2_3200_REFERENCE)
	test_encoder_against_reference();
#endif
	test_stream();
	test_pitch();
	test_damaged_frames();
	if (failures != 0)
		return 1;
	printf("codec2Test: passed\n");
	return 0;
}
