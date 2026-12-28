// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "codec2_3200.h"

#include <math.h>
#include <string.h>

#include "dsp/fxp.h"
#include "mbe/mbe_dsp.h"

#define PI	3.14159265358979323846f
#define TURN	(2.0f * PI)
#define NYQUIST_HZ	4000.0f
#define BINS	MBE_FFT_N

#if defined(RFOUNDRY_CODEC2_BENCH)
#include "hal_time.h"
#define PROFILE_START(t) uint32_t t = hal_micros()
#define PROFILE_ADD(part, t) (decoder->part += hal_micros() - (t))
#else
#define PROFILE_START(t) ((void)0)
#define PROFILE_ADD(part, t) ((void)0)
#endif

static unsigned read_index(const uint8_t *frame, unsigned *bit, unsigned width)
{
	unsigned gray = 0;

	for (unsigned i = 0; i < width; i++, (*bit)++) {
		gray = (gray << 1) | ((frame[*bit / 8] >> (7u - *bit % 8)) & 1u);
	}
	for (unsigned shift = 1; shift < width; shift *= 2) {
		gray ^= gray >> shift;
	}
	return gray;
}

// Appendix A.1 gives pitch and energy as uniform grids and the LSP differences
// as two piecewise uniform grids (docs/spec/codec2-3200.md).
static unsigned lsp_step(unsigned band, unsigned index)
{
	return band >= 3 && band < 6 && index >= 8 ? 200u + 50u * (index - 7u) : 25u * (index + 1u);
}

void codec2_3200_unpack(const uint8_t frame[CODEC2_3200_BYTES], codec2_3200_params_t *params)
{
	unsigned bit = 0;
	params->voiced[0] = read_index(frame, &bit, 1) != 0;
	params->voiced[1] = read_index(frame, &bit, 1) != 0;
	params->pitch_hz = 50.0f + (350.0f / 128.0f) * (float)read_index(frame, &bit, 7);
	params->energy_index = (uint8_t)read_index(frame, &bit, 5);
	float energy_db = -10.0f + (50.0f / 32.0f) * (float)params->energy_index;
	params->energy = powf(10.0f, energy_db / 10.0f);

	unsigned hz = 0;
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		unsigned index = read_index(frame, &bit, 5);
		hz += lsp_step(i, index);
		params->lsp_hz[i] = (uint16_t)hz;
	}
}

static void write_index(uint8_t *frame, unsigned *bit, unsigned index, unsigned width)
{
	unsigned gray = index ^ (index >> 1);

	for (unsigned i = width; i > 0; i--) {
		frame[*bit / 8] |= (uint8_t)(((gray >> (i - 1)) & 1u) << (7u - *bit % 8));
		(*bit)++;
	}
}

static unsigned uniform_index(float steps, unsigned count)
{
	if (!(steps > 0.0f))
		return 0;
	if (steps >= (float)(count - 1))
		return count - 1;
	return (unsigned)(steps + 0.5f);
}

void codec2_3200_pack(const codec2_3200_params_t *params, uint8_t frame[CODEC2_3200_BYTES])
{
	unsigned bit = 0;
	memset(frame, 0, CODEC2_3200_BYTES);
	write_index(frame, &bit, params->voiced[0], 1);
	write_index(frame, &bit, params->voiced[1], 1);
	write_index(frame, &bit, uniform_index((params->pitch_hz - 50.0f) * (128.0f / 350.0f), 128), 7);
	float db = params->energy > 0.0f ? 10.0f * log10f(params->energy) : -10.0f;
	write_index(frame, &bit, uniform_index((db + 10.0f) * (32.0f / 50.0f), 32), 5);

	unsigned previous = 0;
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		int target = (int)params->lsp_hz[i] - (int)previous;
		// Leave at least one minimum step for each trailing root and one before Nyquist.
		unsigned limit = 4000u - previous - 25u * (CODEC2_3200_LSPS - i);
		unsigned index = 0;
		for (unsigned j = 1; j < 32; j++) {
			unsigned lower = lsp_step(i, j - 1);
			unsigned upper = lsp_step(i, j);
			if (upper > limit || 2 * target <= (int)(lower + upper))
				break;
			index = j;
		}
		write_index(frame, &bit, index, 5);
		previous += lsp_step(i, index);
	}
}

void codec2_3200_decoder_reset(codec2_3200_decoder_t *decoder)
{
	memset(decoder, 0, sizeof(*decoder));
	decoder->noise = 1;
}

// Reserve room for the remaining LSPs if a damaged frame puts the upper
// frequencies too close to Nyquist. The transmitted positive steps preserve order.
static void limit_lsp(codec2_3200_params_t *params)
{
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		unsigned ceiling = 4000u - 25u * (CODEC2_3200_LSPS - i);
		if (params->lsp_hz[i] > ceiling)
			params->lsp_hz[i] = (uint16_t)ceiling;
	}
}

static void lsp_to_lpc(const float *lsp, float *lpc)
{
	float poly[2][CODEC2_3200_LSPS + 2] = { { 1.0f, 1.0f }, { 1.0f, -1.0f } };

	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		float *p = poly[i % 2];
		float r = -2.0f * cosf(lsp[i] * (PI / NYQUIST_HZ));
		// Traverse backward so each multiply reads the old coefficients.
		for (unsigned k = i - i % 2 + 3; k >= 2; k--) {
			p[k] += r * p[k - 1] + p[k - 2];
		}
		p[1] += r;
	}
	for (unsigned k = 0; k <= CODEC2_3200_LSPS; k++) {
		lpc[k] = (poly[0][k] + poly[1][k]) * 0.5f;
	}
}

#if defined(CODEC2_3200_REFERENCE)
static void lpc_response(const float *lpc, float cos_w, float sin_w, float *re, float *im)
{
	float real = lpc[CODEC2_3200_LSPS];
	float imag = 0.0f;

	for (unsigned i = CODEC2_3200_LSPS; i > 0; i--) {
		float next = lpc[i - 1] + real * cos_w + imag * sin_w;
		imag = imag * cos_w - real * sin_w;
		real = next;
	}
	*re = real;
	*im = imag;
}

static void lpc_power(const float *lpc, float energy, float *power)
{
	for (unsigned bin = 0; bin <= BINS; bin++) {
		float w = (PI / BINS) * (float)bin;
		float re, im;
		lpc_response(lpc, cosf(w), sinf(w), &re, &im);
		power[bin] = energy / fmaxf(re * re + im * im, 1.0e-8f);
	}
}

static void add_harmonic(float *samples, float w, float phase, float magnitude)
{
	float now = magnitude * cosf(phase - (float)CODEC2_3200_SUBFRAME * w);
	float next = magnitude * cosf(phase - (float)(CODEC2_3200_SUBFRAME - 1) * w);
	float coefficient = 2.0f * cosf(w);

	for (unsigned i = 0; i < 2 * CODEC2_3200_SUBFRAME; i++) {
		samples[i] += now;
		float following = coefficient * next - now;
		now = next;
		next = following;
	}
}

static void synthesize(codec2_3200_decoder_t *decoder, float pitch, bool voiced, float energy,
		       const float *lsp, int16_t *pcm)
{
	float lpc[CODEC2_3200_LSPS + 1];
	float power[BINS + 1];
	float samples[2 * CODEC2_3200_SUBFRAME] = { 0 };

	PROFILE_START(spectrum_start);
	lsp_to_lpc(lsp, lpc);
	lpc_power(lpc, energy, power);

	PROFILE_ADD(spectrum_us, spectrum_start);

	float spacing = voiced ? pitch : 50.0f;
	float step = spacing * (PI / NYQUIST_HZ);
	float bins_per_harmonic = spacing * (BINS / NYQUIST_HZ);
	decoder->phase = fmodf(decoder->phase + (float)CODEC2_3200_SUBFRAME * step, TURN);
	for (unsigned m = 1; (float)m * spacing < NYQUIST_HZ; m++) {
		PROFILE_START(harmonics_start);
		float band = 0.0f;
		unsigned first = (unsigned)(((float)m - 0.5f) * bins_per_harmonic + 0.5f);
		unsigned last = (unsigned)(((float)m + 0.5f) * bins_per_harmonic + 0.5f);
		for (unsigned bin = first; bin < last && bin <= BINS; bin++) {
			band += power[bin];
		}

		float w = (float)m * step;
		float re, im;
		lpc_response(lpc, cosf(w), sinf(w), &re, &im);
		float excitation = voiced ? (float)m * decoder->phase :
				   (float)(mbe_rand(&decoder->noise) >> 8) * (TURN / 16777216.0f);
		float phase = excitation - atan2f(im, re);
		float magnitude = 2.0f * sqrtf(band);
		PROFILE_ADD(harmonics_us, harmonics_start);
		PROFILE_START(synthesis_start);
		add_harmonic(samples, w, phase, magnitude);
		PROFILE_ADD(synthesis_us, synthesis_start);
	}

	for (unsigned i = 0; i < CODEC2_3200_SUBFRAME; i++) {
		float rise = (float)i / (float)CODEC2_3200_SUBFRAME;
		float sample = decoder->overlap[i] + samples[i] * rise;
		pcm[i] = (int16_t)lrintf(fminf(fmaxf(sample, INT16_MIN), INT16_MAX));
		decoder->overlap[i] = samples[CODEC2_3200_SUBFRAME + i] * (1.0f - rise);
	}
}

#else
#define LPC_SCALE	262144.0f	// Q18, with headroom for the unscaled FFT
#define PCM_SHIFT	4u
#define PCM_SCALE	(1u << PCM_SHIFT)
#define BIN_SHIFT	(32u - MBE_FFT_LOG - 1u)
#define MAX_HARMONICS	79u		// 50 Hz through the last frequency below Nyquist

typedef struct {
	uint32_t position;
	int32_t re, im;
} harmonic_t;

static void lpc_fft(const float *lpc, int32_t *fft)
{
	memset(fft, 0, 2 * BINS * sizeof *fft);
	for (unsigned i = 0; i <= CODEC2_3200_LSPS; i++) {
		fft[i] = (int32_t)lrintf(lpc[i] * LPC_SCALE);
	}
	mbe_rfft(fft);
}

#define LOG_ONE	2048
#define POWER_SHIFT	20
#define Q15_ONE	32768

static int32_t energy_log2(uint8_t index)
{
	// log2(10) in Q11, applied to the energy grid in Appendix A.1.
	return ((5 * (int32_t)index - 32) * 6803) / 32;
}

static uint64_t bin_power(const int32_t *fft, unsigned bin)
{
	int32_t re = fft[bin == BINS ? 1 : 2 * bin];
	int32_t im = bin == 0 || bin == BINS ? 0 : fft[2 * bin + 1];
	uint64_t norm = (uint64_t)(fxp_mul64(re, re) + fxp_mul64(im, im));

	// The squared input is Q36. Floor it at 1e-8, as the reference does.
	int32_t exponent = (36 + POWER_SHIFT) * LOG_ONE - mbe_log2_q11_64(norm < 687u ? 687u : norm);
	if (exponent >= 30 * LOG_ONE)
		return (uint64_t)mbe_exp2_q11(exponent - POWER_SHIFT * LOG_ONE) << POWER_SHIFT;
	return (uint32_t)mbe_exp2_q11(exponent);
}

static int32_t unit_limit(int32_t value)
{
	if (value > Q15_ONE)
		return Q15_ONE;
	if (value < -Q15_ONE)
		return -Q15_ONE;
	return value;
}

static void harmonic_amp(harmonic_t *harmonic, const int32_t *fft, uint64_t band, int32_t energy,
			 uint32_t excitation)
{
	unsigned bin = harmonic->position >> BIN_SHIFT;
	int32_t weight = (int32_t)((harmonic->position >> (BIN_SHIFT - 15u)) & 0x7fffu);
	int32_t re = fft[2 * bin];
	int32_t im = fft[2 * bin + 1];
	int32_t next_re = fft[bin + 1 == BINS ? 1 : 2 * (bin + 1)];
	int32_t next_im = bin + 1 == BINS ? 0 : fft[2 * (bin + 1) + 1];

	re += fxp_mulshr16(next_re - re, weight, 15);
	im += fxp_mulshr16(next_im - im, weight, 15);
	if (re == 0 && im == 0)
		re = 1;

	// Scale before taking the squared norm, then apply conj(A) / |A|.
	uint32_t axes = (uint32_t)(re < 0 ? -re : re) | (uint32_t)(im < 0 ? -im : im);
	int shift = 18 - __builtin_clz(axes);
	if (shift > 0) {
		re >>= shift;
		im >>= shift;
	}
	uint32_t norm = (uint32_t)(re * re + im * im);
	int32_t inverse = mbe_exp2_q11(29 * LOG_ONE - mbe_log2_q11(norm) / 2);
	int32_t unit_re = unit_limit(fxp_mulshr(re, inverse, 14));
	int32_t unit_im = unit_limit(fxp_mulshr(im, inverse, 14));
	int32_t c = mbe_cos(excitation), s = mbe_cos(excitation - 0x40000000u);
	int32_t rot_re = unit_limit(fxp_mulshr16(unit_re, c, 15) + fxp_mulshr16(unit_im, s, 15));
	int32_t rot_im = unit_limit(fxp_mulshr16(unit_re, s, 15) - fxp_mulshr16(unit_im, c, 15));

	// Bound the magnitude to leave headroom for the unscaled inverse FFT.
	int32_t magnitude = band == 0 ? 0 :
		mbe_exp2_q11((energy + mbe_log2_q11_64(band) - POWER_SHIFT * LOG_ONE) / 2 + PCM_SHIFT * LOG_ONE);
	if (magnitude > Q15_ONE * (int32_t)PCM_SCALE)
		magnitude = Q15_ONE * (int32_t)PCM_SCALE;
	harmonic->re = fxp_mulshr16(magnitude, rot_re, 15);
	harmonic->im = fxp_mulshr16(magnitude, rot_im, 15);
}

static void add_bin(int32_t *fft, unsigned bin, int32_t re, int32_t im)
{
	if (bin == BINS) {
		fft[1] += re;
	} else {
		fft[2 * bin] += re;
		fft[2 * bin + 1] += im;
	}
}

static void synthesize(codec2_3200_decoder_t *decoder, float pitch, bool voiced, int32_t energy,
		       const float *lsp, int16_t *pcm)
{
	float lpc[CODEC2_3200_LSPS + 1];
	int32_t fft[2 * BINS];
	harmonic_t harmonics[MAX_HARMONICS];

	PROFILE_START(spectrum_start);
	lsp_to_lpc(lsp, lpc);
	lpc_fft(lpc, fft);
	PROFILE_ADD(spectrum_us, spectrum_start);

	PROFILE_START(harmonics_start);
	float spacing = voiced ? pitch : 50.0f;
	uint32_t step = (uint32_t)(spacing * (4294967296.0f / 8000.0f));
	const uint32_t half_bin = 1u << (BIN_SHIFT - 1u);
	decoder->phase += CODEC2_3200_SUBFRAME * step;
	unsigned count = 0;
	for (uint32_t position = step; position < 0x80000000u && count < MAX_HARMONICS; position += step) {
		uint64_t band = 0;
		unsigned first = (position - step / 2u + half_bin) >> BIN_SHIFT;
		unsigned last = (position + step / 2u + half_bin) >> BIN_SHIFT;
		for (unsigned bin = first; bin < last && bin <= BINS; bin++) {
			band += bin_power(fft, bin);
		}
		harmonic_t *harmonic = &harmonics[count++];
		harmonic->position = position;
		uint32_t excitation = voiced ? count * decoder->phase : mbe_rand(&decoder->noise);
		harmonic_amp(harmonic, fft, band, energy, excitation);
	}
	PROFILE_ADD(harmonics_us, harmonics_start);

	PROFILE_START(synthesis_start);
	memset(fft, 0, sizeof fft);
	for (unsigned i = 0; i < count; i++) {
		const harmonic_t *h = &harmonics[i];
		unsigned bin = h->position >> BIN_SHIFT;
		int32_t weight = (int32_t)((h->position >> (BIN_SHIFT - 15u)) & 0x7fffu);
		int32_t re = fxp_mulshr16(h->re, weight, 15);
		int32_t im = fxp_mulshr16(h->im, weight, 15);

		// Split off-bin amplitude between adjacent bins to reduce pitch rounding.
		add_bin(fft, bin, h->re - re, h->im - im);
		add_bin(fft, bin + 1, re, im);
	}
	mbe_irfft(fft);
	PROFILE_ADD(synthesis_us, synthesis_start);

	for (unsigned i = 0; i < CODEC2_3200_SUBFRAME; i++) {
		int32_t rise = (int32_t)((32768u * i) / CODEC2_3200_SUBFRAME);
		int32_t sample = decoder->overlap[i] + fxp_mulshr16(fft[2 * BINS - CODEC2_3200_SUBFRAME + i], rise, 15);
		sample = (sample + (int32_t)(PCM_SCALE / 2)) >> PCM_SHIFT;
		if (sample > INT16_MAX)
			sample = INT16_MAX;
		if (sample < INT16_MIN)
			sample = INT16_MIN;
		pcm[i] = (int16_t)sample;
		decoder->overlap[i] = fxp_mulshr16(fft[i], 32768 - rise, 15);
	}
}
#endif

void codec2_3200_decode(codec2_3200_decoder_t *decoder, const uint8_t frame[CODEC2_3200_BYTES],
		      int16_t pcm[CODEC2_3200_SAMPLES])
{
	codec2_3200_params_t params;
	float lsp[CODEC2_3200_LSPS];

	codec2_3200_unpack(frame, &params);
	limit_lsp(&params);
	if (!decoder->started) {
		decoder->previous = params;
		decoder->started = true;
	}

	const codec2_3200_params_t *previous = &decoder->previous;
	float pitch = params.pitch_hz;
	if (previous->voiced[1])
		pitch = params.voiced[1] ? 0.5f * (pitch + previous->pitch_hz) : previous->pitch_hz;
	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		lsp[i] = 0.5f * (float)(previous->lsp_hz[i] + params.lsp_hz[i]);
	}
#if defined(CODEC2_3200_REFERENCE)
	float energy = params.energy;
	float midpoint = sqrtf(previous->energy * energy);
#else
	int32_t energy = energy_log2(params.energy_index);
	int32_t midpoint = (energy_log2(previous->energy_index) + energy) / 2;
#endif
	synthesize(decoder, pitch, params.voiced[0], midpoint, lsp, pcm);

	for (unsigned i = 0; i < CODEC2_3200_LSPS; i++) {
		lsp[i] = (float)params.lsp_hz[i];
	}
	synthesize(decoder, params.pitch_hz, params.voiced[1], energy, lsp, pcm + CODEC2_3200_SUBFRAME);
	decoder->previous = params;
}
