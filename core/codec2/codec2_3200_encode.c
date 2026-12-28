// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "codec2_3200.h"

#include <math.h>
#include <string.h>

#ifdef RFOUNDRY_CODEC2_BENCH_PCM
#include "hal_time.h"
#endif

enum {
	SAMPLE_RATE = 8000,
	PITCH_MIN_LAG = 20,
	PITCH_MAX_LAG = 160,
	LPC_WINDOW = 279,
	LPC_ORDER = CODEC2_3200_LSPS,
	LSP_HALF = LPC_ORDER / 2,
	LSP_SCAN_STEPS = 256,
};
#define PI 3.14159265358979323846f

static void push_subframe(codec2_3200_encoder_t *encoder, const int16_t *pcm)
{
	const unsigned keep = CODEC2_3200_HISTORY - CODEC2_3200_SUBFRAME;
	memmove(encoder->history, encoder->history + CODEC2_3200_SUBFRAME, keep * sizeof *pcm);
	memcpy(encoder->history + keep, pcm, CODEC2_3200_SUBFRAME * sizeof *pcm);
}

// The last 20 ms score each lag against the preceding history. Decimate the
// correlation pairs and favor the earliest strong peak to reject pitch multiples.
static float estimate_pitch(const int16_t *history, bool *voiced)
{
	const int16_t *current = history + PITCH_MAX_LAG + 1;
	const unsigned count = (CODEC2_3200_HISTORY - PITCH_MAX_LAG) / 2;
	float samples[PITCH_MAX_LAG / 2];
	float mean = 0.0f;
	for (unsigned i = 0; i < count; i++)
		mean += (float)current[2 * i];
	mean /= (float)count;

	float power = 0.0f;
	for (unsigned i = 0; i < count; i++) {
		samples[i] = (float)current[2 * i] - mean;
		power += samples[i] * samples[i];
	}
	*voiced = false;
	if (power < (float)count * 16.0f * 16.0f)
		return 50.0f;

	// One guard lag on each side supports interpolation at the pitch limits.
	float scores[PITCH_MAX_LAG - PITCH_MIN_LAG + 3];
	const unsigned last = (unsigned)(sizeof scores / sizeof scores[0]) - 2;
	unsigned best = 1;
	float best_score = 0.0f;
	for (unsigned i = 0; i <= last + 1; i++) {
		const int16_t *prior = current - (PITCH_MIN_LAG - 1 + i);
		float dot = 0.0f, dc = 0.0f, prior_power = 0.0f;
		for (unsigned j = 0; j < count; j++) {
			float sample = (float)prior[2 * j] - mean;
			dot += sample * samples[j];
			dc += sample;
			prior_power += sample * sample;
		}
		prior_power -= dc * dc / (float)count;
		scores[i] = dot > 0.0f && prior_power > 0.0f ? dot * dot / (power * prior_power) : 0.0f;
		if (i >= 1 && i <= last && scores[i] > best_score) {
			best = i;
			best_score = scores[i];
		}
	}
	if (best_score < 0.40f)
		return 50.0f;

	for (unsigned i = 1; i < best; i++) {
		if (scores[i] >= 0.88f * best_score && scores[i] >= scores[i + 1] &&
		    scores[i] >= scores[i - 1]) {
			best = i;
			break;
		}
	}
	float lag = (float)(PITCH_MIN_LAG - 1 + best);
	float span = 2.0f * scores[best] - scores[best - 1] - scores[best + 1];
	if (span > 0.0f) {
		float offset = 0.5f * (scores[best + 1] - scores[best - 1]) / span;
		lag += fminf(0.5f, fmaxf(-0.5f, offset));
	}
	*voiced = true;
	return (float)SAMPLE_RATE / lag;
}

// Solve the windowed autocorrelation equations by Levinson recursion. The
// small diagonal load keeps the predictor stable on nearly periodic inputs.
static float analyze_lpc(const int16_t *pcm, float *lpc)
{
	float windowed[LPC_WINDOW];
	float mean = 0.0f;
	for (unsigned i = 0; i < LPC_WINDOW; i++)
		mean += (float)pcm[i];
	mean /= LPC_WINDOW;

	// Generate the Hann window with a cosine recurrence. The windowed energy
	// uses the published 512-point spectral normalization.
	float cos_step = cosf(2.0f * PI / (LPC_WINDOW - 1));
	float c = 1.0f, previous = cos_step;
	for (unsigned i = 0; i < LPC_WINDOW; i++) {
		windowed[i] = ((float)pcm[i] - mean) * (0.5f - 0.5f * c);
		float next = 2.0f * cos_step * c - previous;
		previous = c;
		c = next;
	}
	float r[LPC_ORDER + 1];
	for (unsigned lag = 0; lag <= LPC_ORDER; lag++) {
		float sum = 0.0f;
		for (unsigned i = lag; i < LPC_WINDOW; i++)
			sum += windowed[i] * windowed[i - lag];
		r[lag] = sum;
	}
	lpc[0] = 1.0f;
	float error = r[0] * 1.00001f;
	if (error == 0.0f)
		return 0.0f;

	for (unsigned order = 1; order <= LPC_ORDER; order++) {
		float residual = r[order];
		for (unsigned j = 1; j < order; j++)
			residual += lpc[j] * r[order - j];
		float k = -residual / error;
		for (unsigned j = 1; j <= order / 2; j++) {
			float a = lpc[j], b = lpc[order - j];
			lpc[j] = a + k * b;
			lpc[order - j] = b + k * a;
		}
		lpc[order] = k;
		error *= 1.0f - k * k;
		if (error <= 0.0f)
			return 0.0f;
	}
	return error / (512.0f * (3.0f / 8.0f) * (LPC_WINDOW - 1));
}

// Evaluate a real symmetric polynomial on the unit circle using cos(w)
// and the cosine recurrence. The trivial roots at 0 and pi were divided out.
static float lsp_polynomial(const float *poly, float x)
{
	float previous = 1.0f, current = x;
	float value = poly[LSP_HALF] + 2.0f * poly[LSP_HALF - 1] * current;
	for (unsigned n = 2; n <= LSP_HALF; n++) {
		float next = 2.0f * x * current - previous;
		value += 2.0f * poly[LSP_HALF - n] * next;
		previous = current;
		current = next;
	}
	return value;
}

static bool find_lsps(const float *lpc, uint16_t *lsp)
{
	float p[LSP_HALF + 1] = { 1.0f }, q[LSP_HALF + 1] = { 1.0f };
	for (unsigned i = 1; i <= LSP_HALF; i++) {
		float reverse = lpc[LPC_ORDER + 1 - i];
		p[i] = lpc[i] + reverse - p[i - 1];
		q[i] = lpc[i] - reverse + q[i - 1];
	}

	float left = 1.0f;
	unsigned grid = 1;
	for (unsigned i = 0; i < LPC_ORDER; i++) {
		const float *poly = i % 2 == 0 ? p : q;
		float y = lsp_polynomial(poly, left);
		for (; grid <= LSP_SCAN_STEPS; grid++) {
			float right = cosf((PI / LSP_SCAN_STEPS) * (float)grid);
			if ((lsp_polynomial(poly, right) > 0.0f) == (y > 0.0f)) {
				left = right;
				continue;
			}
			for (unsigned j = 0; j < 12; j++) {
				float mid = (left + right) * 0.5f;
				if ((lsp_polynomial(poly, mid) > 0.0f) == (y > 0.0f))
					left = mid;
				else
					right = mid;
			}
			left = (left + right) * 0.5f;
			lsp[i] = (uint16_t)(acosf(left) * (4000.0f / PI) + 0.5f);
			break;
		}
		if (grid > LSP_SCAN_STEPS)
			return false;
	}
	return true;
}

void codec2_3200_encoder_reset(codec2_3200_encoder_t *encoder)
{
	memset(encoder, 0, sizeof *encoder);
}

void codec2_3200_encode(codec2_3200_encoder_t *encoder, const int16_t pcm[CODEC2_3200_SAMPLES],
		      uint8_t frame[CODEC2_3200_BYTES])
{
	codec2_3200_params_t params = { 0 };
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	uint32_t start = hal_micros();
#endif
	push_subframe(encoder, pcm);
	estimate_pitch(encoder->history, &params.voiced[0]);
	push_subframe(encoder, pcm + CODEC2_3200_SUBFRAME);
	params.pitch_hz = estimate_pitch(encoder->history, &params.voiced[1]);
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	uint32_t lpc_start = hal_micros();
	encoder->pitch_us += lpc_start - start;
#endif

	float lpc[LPC_ORDER + 1];
	params.energy = analyze_lpc(encoder->history + (CODEC2_3200_HISTORY - LPC_WINDOW) / 2, lpc);
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	uint32_t pack_start = hal_micros();
	encoder->lpc_us += pack_start - lpc_start;
#endif
	if (params.energy <= 0.0f || !find_lsps(lpc, params.lsp_hz)) {
		for (unsigned i = 0; i < LPC_ORDER; i++)
			params.lsp_hz[i] = (uint16_t)((4000u * (i + 1u)) / (LPC_ORDER + 1u));
	}
	codec2_3200_pack(&params, frame);
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	encoder->pack_us += hal_micros() - pack_start;
#endif
}
