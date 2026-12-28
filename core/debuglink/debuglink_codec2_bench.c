// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#if defined(RFOUNDRY_CODEC2_BENCH)
#include <stddef.h>
#include <string.h>

#include "app/rtos_static.h"
#include "queue.h"
#include "board.h"
#include "codec2/codec2_3200.h"
#include "codec2_bench_frames.h"
#include "debuglink/debuglink_proto.h"
#include "hal_time.h"
#include "radio/radio.h"
#include "radio/tx_limit.h"

#define FRAMES (sizeof(fixture) / sizeof(fixture[0]))
#define STACK_WORDS 1280
#define FRAME_US (AUDIO_BLOCK_MS * 1000u)
#define LIVE_QUEUE_BLOCKS 2u
#define LIVE_QUEUE_TIMEOUT_MS 100u

_Static_assert(AUDIO_BLOCK_SAMPLES == CODEC2_3200_SAMPLES, "Codec 2 PCM block size");

enum { BENCH_IDLE, BENCH_TIMING, BENCH_PLAYING, BENCH_DONE, BENCH_FAILED };

static TaskHandle_t task;
static volatile uint8_t state;
static codec2_3200_decoder_t decoder;
static int16_t pcm[FRAMES][CODEC2_3200_SAMPLES];
static uint32_t frames, min_us, max_us, total_us, late_frames, stack_free;
static volatile uint32_t played, gaps, max_callback_us, last_callback_us;
static bool ready;
static QueueHandle_t live_queue;
static uint8_t live_repeats;
static uint32_t stream_frames;
static bool have_callback;
static volatile uint32_t pcm_underruns;
static uint32_t queue_timeouts;

static void reset_decoder(void)
{
	codec2_3200_decoder_reset(&decoder);
	frames = max_us = total_us = late_frames = 0;
	min_us = UINT32_MAX;
}

static void decode_frame(const uint8_t *frame, int16_t *output)
{
	uint32_t start = hal_micros();
	codec2_3200_decode(&decoder, frame, output);
	uint32_t elapsed = hal_micros() - start;

	min_us = elapsed < min_us ? elapsed : min_us;
	max_us = elapsed > max_us ? elapsed : max_us;
	total_us += elapsed;
	late_frames += elapsed >= FRAME_US;
	frames++;
}

static void decode(void)
{
	reset_decoder();
	for (unsigned i = 0; i < FRAMES; i++) {
		decode_frame(fixture[i], pcm[i]);
		vTaskDelay(1);
	}
	ready = true;
}

static void play_block(const int16_t *mic, int16_t *speaker, void *ctx)
{
	(void)mic;
	(void)ctx;
	if (played >= stream_frames) {
		memset(speaker, 0, sizeof pcm[0]);
		return;
	}

	uint32_t now = hal_micros();
	if (have_callback) {
		uint32_t elapsed = now - last_callback_us;
		if (elapsed > max_callback_us)
			max_callback_us = elapsed;
		gaps += elapsed > FRAME_US + FRAME_US / 2;
	}
	last_callback_us = now;
	have_callback = true;

	if (live_repeats) {
		if (xQueueReceive(live_queue, speaker, 0) != pdTRUE) {
			memset(speaker, 0, sizeof pcm[0]);
			pcm_underruns++;
			return;
		}
	} else {
		memcpy(speaker, pcm[played], sizeof pcm[0]);
	}
	played++;
}

// The audio task drains the queue at its hardware sample rate. The producer
// blocks on a full queue so the benchmark cannot predecode the whole fixture.
static bool queue_frame(unsigned i)
{
	int16_t block[CODEC2_3200_SAMPLES];

	decode_frame(fixture[i % FRAMES], block);
	if (xQueueSend(live_queue, block, pdMS_TO_TICKS(LIVE_QUEUE_TIMEOUT_MS)) == pdTRUE)
		return true;
	queue_timeouts++;
	return false;
}

static bool play(void)
{
	const hal_audio_t *audio = board.audio;
	played = gaps = max_callback_us = 0;
	have_callback = false;
	stream_frames = live_repeats ? (uint32_t)FRAMES * live_repeats : FRAMES;
	unsigned primed = 0;

	if (live_repeats) {
		ready = false;
		reset_decoder();
		if (!live_queue)
			live_queue = RTOS_QUEUE(LIVE_QUEUE_BLOCKS, sizeof pcm[0]);
		xQueueReset(live_queue);
		while (primed < stream_frames && primed < LIVE_QUEUE_BLOCKS) {
			if (!queue_frame(primed))
				return false;
			primed++;
		}
	}
	if (!audio->start(play_block, NULL))
		return false;

	audio->speaker_pcm(true);
	uint32_t start = hal_millis();
	uint32_t timeout_ms = stream_frames * AUDIO_BLOCK_MS + 1000u;
	bool ok = true;

	if (live_repeats) {
		for (unsigned i = primed; i < stream_frames; i++) {
			if (hal_millis() - start >= timeout_ms || !queue_frame(i)) {
				ok = false;
				break;
			}
		}
	}
	while (ok && played < stream_frames && hal_millis() - start < timeout_ms) {
		vTaskDelay(pdMS_TO_TICKS(5));
	}
	// The driver can still have the final block in its speaker queue.
	vTaskDelay(pdMS_TO_TICKS(60));
	audio->speaker_pcm(false);
	audio->stop();
	return ok && played == stream_frames;
}

static void codec2_bench_task(void *arg)
{
	(void)arg;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		bool ok = true;
		if (state == BENCH_TIMING)
			decode();
		else
			ok = play();
		stack_free = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
		taskENTER_CRITICAL();
		state = ok ? BENCH_DONE : BENCH_FAILED;
		taskEXIT_CRITICAL();
	}
}

static uint8_t start(uint8_t mode, uint8_t repeats)
{
	tx_limit_info_t tx;
	tx_limit_get(&tx, NULL, 0);
	if (!tx.block || radio_get_state() != RS_IDLE)
		return DL_ST_REFUSED;
	if (state == BENCH_TIMING || state == BENCH_PLAYING)
		return DL_ST_BUSY;
	bool playback = mode != DL_PROBE_CODEC2_TIMING;
	if (playback && ((mode == DL_PROBE_CODEC2_PLAYBACK && !ready) || !board.audio ||
			 !board.audio->start || !board.audio->stop || !board.audio->speaker_pcm))
		return DL_ST_UNAVAILABLE;
	if (!task)
		RTOS_TASK(codec2_bench_task, "codec2", STACK_WORDS, NULL, tskIDLE_PRIORITY + 1, &task);
	if (!playback)
		played = gaps = max_callback_us = 0;
	live_repeats = repeats;
	pcm_underruns = queue_timeouts = 0;
	state = playback ? BENCH_PLAYING : BENCH_TIMING;
	xTaskNotifyGive(task);
	return DL_ST_OK;
}

size_t debuglink_codec2_bench(const uint8_t *req, size_t len, uint8_t *out, size_t cap)
{
	if (req[0] == DL_PROBE_OP_CODEC2_START) {
		out[0] = DL_ST_BAD_ARG;
		if (len == 2 && req[1] <= DL_PROBE_CODEC2_PLAYBACK)
			out[0] = start(req[1], 0);
		else if (len == 3 && req[1] == DL_PROBE_CODEC2_LIVE &&
			 req[2] >= 1u && req[2] <= DL_PROBE_CODEC2_MAX_REPEATS)
			out[0] = start(req[1], req[2]);
		return 1;
	}
	if (len != 1 || cap < 58) {
		out[0] = DL_ST_BAD_ARG;
		return 1;
	}
	out[0] = DL_ST_OK;
	uint8_t snapshot = state;
	out[1] = snapshot;
	uint32_t results[14] = { 0 };
	if (snapshot == BENCH_DONE || snapshot == BENCH_FAILED) {
		results[0] = frames;
		results[1] = min_us;
		results[2] = max_us;
		results[3] = total_us;
		results[4] = late_frames;
		results[5] = stack_free;
		results[6] = played;
		results[7] = gaps;
		results[8] = max_callback_us;
		results[9] = decoder.spectrum_us;
		results[10] = decoder.harmonics_us;
		results[11] = decoder.synthesis_us;
		results[12] = pcm_underruns;
		results[13] = queue_timeouts;
	}
	for (unsigned i = 0; i < sizeof results / sizeof results[0]; i++) {
		for (unsigned j = 0; j < 4; j++) {
			out[2 + 4 * i + j] = (uint8_t)(results[i] >> (8u * j));
		}
	}
	return 58;
}
#endif
