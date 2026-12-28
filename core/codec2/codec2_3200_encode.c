// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "codec2_3200.h"

#include <math.h>
#include <string.h>

#ifndef CODEC2_3200_REFERENCE
#include "mbe/mbe_dsp.h"

// Each analysis stage has large buffers. Out of line, only one stage's are on the stack at a time.
#define STAGE	MBE_HOT __attribute__((noinline)) static
#endif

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

// Refine the peak between whole lags with a parabola through its neighbors.
static float peak_pitch(const float *scores, unsigned best)
{
	float lag = (float)(PITCH_MIN_LAG - 1 + best);
	float span = 2.0f * scores[best] - scores[best - 1] - scores[best + 1];
	if (span > 0.0f) {
		float offset = 0.5f * (scores[best + 1] - scores[best - 1]) / span;
		lag += fminf(0.5f, fmaxf(-0.5f, offset));
	}
	return (float)SAMPLE_RATE / lag;
}

static unsigned earliest_peak(const float *scores, unsigned best)
{
	float limit = 0.88f * scores[best];
	for (unsigned i = 1; i < best; i++) {
		if (scores[i] >= limit && scores[i] >= scores[i + 1] && scores[i] >= scores[i - 1])
			return i;
	}
	return best;
}

#ifdef CODEC2_3200_REFERENCE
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

	*voiced = true;
	return peak_pitch(scores, earliest_peak(scores, best));
}
#else
// The same search in integers. Samples are scaled to 13 bits, so 80 products fit an int32_t. The window's sum and
// power slide by one sample from a lag to the next of the same parity, which leaves one product per sample.
STAGE float estimate_pitch(const int16_t *history, bool *voiced)
{
	enum { COUNT = (CODEC2_3200_HISTORY - PITCH_MAX_LAG) / 2, LAGS = PITCH_MAX_LAG - PITCH_MIN_LAG + 3 };
	int16_t scaled[CODEC2_3200_HISTORY];
	int32_t peak = 0;
	for (unsigned i = 0; i < CODEC2_3200_HISTORY; i++) {
		int32_t v = history[i] < 0 ? -(int32_t)history[i] : history[i];
		if (v > peak)
			peak = v;
	}
	unsigned shift = 0;
	while ((peak >> shift) > 4095)
		shift++;
	for (unsigned i = 0; i < CODEC2_3200_HISTORY; i++)
		scaled[i] = (int16_t)(history[i] >> shift);

	// The current window starts one sample past the longest lag, for the guard lag.
	const int16_t *current = scaled + PITCH_MAX_LAG + 1;
	int32_t sum = 0, squares = 0;
	for (unsigned i = 0; i < COUNT; i++) {
		int32_t v = current[2 * i];
		sum += v;
		squares += v * v;
	}
	// COUNT squared times the variance. The threshold is an RMS of 16 at the input's scale.
	int64_t power = (int64_t)squares * COUNT - (int64_t)sum * sum;
	*voiced = false;
	if (power < ((int64_t)(COUNT * COUNT) * 256) >> (2 * shift) || power <= 0)
		return 50.0f;

	float scores[LAGS];
	float inverse_power = 1.0f / (float)power;
	int32_t prior_sum[2] = { 0 }, prior_squares[2] = { 0 };
	unsigned best = 1;
	float best_score = 0.0f;
	for (unsigned i = 0; i < LAGS; i++) {
		const int16_t *prior = current - (PITCH_MIN_LAG - 1 + i);
		unsigned parity = i & 1u;
		if (i < 2) {
			for (unsigned j = 0; j < COUNT; j++) {
				int32_t v = prior[2 * j];
				prior_sum[parity] += v;
				prior_squares[parity] += v * v;
			}
		} else {
			int32_t in = prior[0], out = prior[2 * COUNT];
			prior_sum[parity] += in - out;
			prior_squares[parity] += in * in - out * out;
		}
		int32_t dot = 0;
		const int16_t *a = current, *b = prior;
		for (unsigned j = 0; j < COUNT / 4; j++) {
			dot += a[0] * b[0];
			dot += a[2] * b[2];
			dot += a[4] * b[4];
			dot += a[6] * b[6];
			a += 8;
			b += 8;
		}
		int64_t covariance = (int64_t)dot * COUNT - (int64_t)sum * prior_sum[parity];
		scores[i] = 0.0f;
		if (covariance <= 0)
			continue;
		int64_t prior_power = (int64_t)prior_squares[parity] * COUNT -
				      (int64_t)prior_sum[parity] * prior_sum[parity];
		if (prior_power <= 0)
			continue;
		float c = (float)covariance;
		scores[i] = c * inverse_power * c / (float)prior_power;
		if (i >= 1 && i < LAGS - 1 && scores[i] > best_score) {
			best = i;
			best_score = scores[i];
		}
	}
	if (best_score < 0.40f)
		return 50.0f;
	*voiced = true;
	return peak_pitch(scores, earliest_peak(scores, best));
}
#endif

// Solve the windowed autocorrelation equations by Levinson recursion. The
// small diagonal load keeps the predictor stable on nearly periodic inputs.
static float solve_lpc(const float *r, float *lpc)
{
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

#ifdef CODEC2_3200_REFERENCE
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
	return solve_lpc(r, lpc);
}
#else
STAGE float analyze_lpc(const int16_t *pcm, float *lpc)
{
	int32_t sum_all = 0;
	for (unsigned i = 0; i < LPC_WINDOW; i++)
		sum_all += pcm[i];
	int32_t mean = sum_all / LPC_WINDOW;

	int32_t peak = 0;
	for (unsigned i = 0; i < LPC_WINDOW; i++) {
		int32_t v = pcm[i] - mean;
		if (v < 0)
			v = -v;
		if (v > peak)
			peak = v;
	}
	if (peak == 0)
		return 0.0f;
	// Scale the peak to 14 or 15 bits, so quiet speech keeps its precision through the window. The mean's fraction is
	// subtracted at that scale: a few steps of noise would otherwise keep an offset that moves their spectrum.
	int up = __builtin_clz((uint32_t)peak + 1u) - 17;
	int32_t fraction = up > 0 ? (sum_all - mean * LPC_WINDOW) * (1 << up) / LPC_WINDOW : 0;

	// A Hann window in Q15, from the shared cosine table.
	int16_t windowed[LPC_WINDOW];
	const uint32_t step = (uint32_t)(0x100000000ull / (LPC_WINDOW - 1));
	for (unsigned i = 0; i < LPC_WINDOW; i++) {
		int32_t v = pcm[i] - mean;
		v = up >= 0 ? v * (1 << up) - fraction : v >> -up;
		int32_t window = (32767 - mbe_cos_i(i * step)) >> 1;
		windowed[i] = (int16_t)((v * window + 16384) >> 15);
	}
	float scale = up >= 0 ? 1.0f / (float)(1u << up) : (float)(1u << -up);
	float r[LPC_ORDER + 1];
	for (unsigned lag = 0; lag <= LPC_ORDER; lag++) {
		int64_t sum = 0;
		for (unsigned i = lag; i < LPC_WINDOW; i++)
			sum += (int32_t)windowed[i] * windowed[i - lag];
		r[lag] = (float)sum * (scale * scale);
	}
	return solve_lpc(r, lpc);
}
#endif

// Divide the trivial roots at 0 and pi out of the symmetric and antisymmetric predictor polynomials.
static void lsp_polynomials(const float *lpc, float *p, float *q)
{
	p[0] = q[0] = 1.0f;
	for (unsigned i = 1; i <= LSP_HALF; i++) {
		float reverse = lpc[LPC_ORDER + 1 - i];
		p[i] = lpc[i] + reverse - p[i - 1];
		q[i] = lpc[i] - reverse + q[i - 1];
	}
}

#ifdef CODEC2_3200_REFERENCE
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
	float p[LSP_HALF + 1], q[LSP_HALF + 1];
	lsp_polynomials(lpc, p, q);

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

#else
// Evaluate a real symmetric polynomial at a phase (2^32 is one turn) as a cosine series. Only the sign is used.
MBE_HOT static bool lsp_positive(const int32_t *poly, uint32_t phase)
{
	int64_t value = (int64_t)poly[LSP_HALF] * 32767;
	uint32_t angle = phase;
	for (unsigned n = 1; n <= LSP_HALF; n++) {
		value += (int64_t)poly[LSP_HALF - n] * (2 * mbe_cos_i(angle));
		angle += phase;
	}
	return value > 0;
}

// Scan the upper half circle in 256 steps and bisect each sign change in phase, so a root converts to Hz directly.
STAGE bool find_lsps(const float *lpc, uint16_t *lsp)
{
	const uint32_t step = 0x80000000u / LSP_SCAN_STEPS;
	float p[LSP_HALF + 1], q[LSP_HALF + 1];
	int32_t fixed[2][LSP_HALF + 1];
	lsp_polynomials(lpc, p, q);
	// A stable predictor of order 10 keeps these below 2^10, so Q20 fits.
	for (unsigned i = 0; i <= LSP_HALF; i++) {
		if (!(fabsf(p[i]) < 1024.0f && fabsf(q[i]) < 1024.0f))
			return false;
		fixed[0][i] = (int32_t)(p[i] * 1048576.0f);
		fixed[1][i] = (int32_t)(q[i] * 1048576.0f);
	}

	uint32_t left = 0;
	unsigned grid = 1;
	for (unsigned i = 0; i < LPC_ORDER; i++) {
		const int32_t *poly = fixed[i % 2];
		bool sign = lsp_positive(poly, left);
		while (grid <= LSP_SCAN_STEPS && lsp_positive(poly, grid * step) == sign)
			left = grid++ * step;
		if (grid > LSP_SCAN_STEPS)
			return false;
		uint32_t right = grid * step;
		for (unsigned j = 0; j < 7; j++) {
			uint32_t mid = left + (right - left) / 2;
			if (lsp_positive(poly, mid) == sign)
				left = mid;
			else
				right = mid;
		}
		left += (right - left) / 2;
		// 8000 Hz is one turn.
		lsp[i] = (uint16_t)(((left >> 13) * 125u + 4096u) >> 13);
	}
	return true;
}
#endif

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
