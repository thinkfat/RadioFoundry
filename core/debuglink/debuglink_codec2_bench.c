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
#include "debuglink/debuglink_codec2_bench.h"
#include "hal_time.h"
#include "radio/radio.h"
#include "radio/tx_limit.h"
#include "ui/fmt.h"
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
#include "dsp/miclimit.h"
#include "radio/mic_gain.h"
#endif

#define FRAMES (sizeof(fixture) / sizeof(fixture[0]))
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
#include "codec2_bench_pcm.h"
#define PCM_FRAMES (sizeof(pcm_fixture) / sizeof(pcm_fixture[0]))
#define PREPARED_CAPACITY (FRAMES > PCM_FRAMES ? FRAMES : PCM_FRAMES)
#else
#define PREPARED_CAPACITY FRAMES
#endif
#define STACK_WORDS 1280
// Keep background work from delaying the producer while the audio and radio tasks can still preempt it.
#define BENCH_TASK_PRIORITY (tskIDLE_PRIORITY + 2)
#define FRAME_US (AUDIO_BLOCK_MS * 1000u)
#define LIVE_QUEUE_BLOCKS 2u
#define LIVE_QUEUE_TIMEOUT_MS 100u

_Static_assert(AUDIO_BLOCK_SAMPLES == CODEC2_3200_SAMPLES, "Codec 2 PCM block size");

enum { BENCH_IDLE, BENCH_TIMING, BENCH_PLAYING, BENCH_DONE, BENCH_FAILED };	// timing includes recording

static TaskHandle_t task;
static volatile uint8_t state;
static codec2_3200_decoder_t decoder;
static int16_t pcm[PREPARED_CAPACITY][CODEC2_3200_SAMPLES];
static uint32_t frames, min_us, max_us, total_us, late_frames, stack_free;
static volatile uint32_t played, gaps, max_callback_us, last_callback_us;
static uint32_t prepared_frames;
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
static bool loopback;
static codec2_3200_encoder_t encoder;
static uint32_t enc_min_us, enc_max_us, enc_total_us, enc_late, max_pipeline_us;

// A live recording: the audio callback queues microphone blocks and the task encodes each as it comes, as a
// transmission would. Only the frames are kept, in the prepared PCM's memory.
#define MIC_QUEUE_BLOCKS 2u
#define MIC_SETTLE_BLOCKS 10u	// the input's first 200 ms, not recorded
typedef struct {
	uint32_t at_us;
	int16_t pcm[CODEC2_3200_SAMPLES];
} mic_block_t;
static QueueHandle_t mic_queue;
static miclimit_t mic_limit;
static uint8_t (*const recorded)[CODEC2_3200_BYTES] = (uint8_t (*)[CODEC2_3200_BYTES])pcm;
static uint32_t mic_target, mic_frames, max_latency_us;
static volatile uint32_t mic_seen, mic_lost;
_Static_assert(DL_PROBE_CODEC2_MAX_MIC_S * 1000u / AUDIO_BLOCK_MS * CODEC2_3200_BYTES <= sizeof pcm,
	       "Codec 2 recording size");
#endif
// What live playback decodes: the fixture or the recording
static const uint8_t (*live_source)[CODEC2_3200_BYTES];
static uint32_t live_source_frames;
static QueueHandle_t live_queue;
static uint8_t live_repeats;
static uint32_t stream_frames;
static bool have_callback;
static volatile uint32_t pcm_underruns;
static uint32_t queue_timeouts;
static uint32_t worst_frame, worst_spectrum_us, worst_harmonics_us, worst_synthesis_us;
static uint32_t worst_off_cpu_us, max_on_cpu_us, late_on_cpu_frames;

#ifdef RFOUNDRY_CODEC2_TASK_TRACE
#define BENCH_TRACE_TASKS 32u
#define BENCH_TASK_NAME_BYTES 12u

typedef struct {
	char name[BENCH_TASK_NAME_BYTES];
	uint32_t frame_us, late_us, worst_us;
} bench_task_time_t;

static volatile bool measure_switches;
static volatile uint32_t switched_out_us, switched_in_us, off_cpu_us;
static bench_task_time_t preemptors[BENCH_TRACE_TASKS];
static unsigned preemptor_count;
static codec2_radio_phase_t radio_phase;

static const char *const radio_phase_names[] = {
	[C2_RADIO_OTHER] = "radio",
	[C2_RADIO_REQUESTS] = "radio.req",
	[C2_RADIO_WATCH] = "radio.watch",
	[C2_RADIO_TICK] = "radio.tick",
	[C2_RADIO_POLL] = "radio.poll",
	[C2_RADIO_PUBLISH] = "radio.pub",
	[C2_RADIO_VOLUME] = "radio.vol",
	[C2_RADIO_BATTERY] = "radio.batt",
	[C2_RADIO_AUDIO] = "radio.audio",
	[C2_RADIO_APRS] = "radio.aprs",
	[C2_RADIO_STATUS] = "radio.stat",
	[C2_RADIO_RELOAD] = "radio.load",
	[C2_RADIO_BEEP] = "radio.beep",
	[C2_RADIO_POSITION] = "radio.pos",
	[C2_RADIO_RETUNE] = "radio.tune",
	[C2_RADIO_SAVE] = "radio.save",
	[C2_RADIO_RSSI] = "radio.rssi",
	[C2_RADIO_RX] = "radio.rx",
	[C2_RADIO_SCAN] = "radio.scan",
	[C2_RADIO_ROAM] = "radio.roam",
	[C2_RADIO_SQUELCH] = "radio.sql",
	[C2_RADIO_OUTPUT] = "radio.out",
};

static void account_slice(const char *name, uint32_t elapsed)
{
	for (unsigned i = 0; i < BENCH_TRACE_TASKS; i++) {
		bench_task_time_t *entry = &preemptors[i];
		if (i == preemptor_count) {
			str_copy(entry->name, sizeof entry->name, name);
			preemptor_count++;
		}
		if (strncmp(entry->name, name, sizeof entry->name - 1) == 0) {
			entry->frame_us += elapsed;
			return;
		}
	}
}

// The scheduler calls these hooks with interrupts masked. Sample the outgoing
// task's name here while its control block is valid.
void debuglink_codec2_switch_out(const void *handle, const char *name)
{
	if (!measure_switches)
		return;
	uint32_t now = hal_micros();
	if (handle == task) {
		switched_out_us = now;
		return;
	}
	const char *label = strcmp(name, "radio") == 0 ? radio_phase_names[radio_phase] : name;
	account_slice(label, now - switched_in_us);
}

void debuglink_codec2_switch_in(const void *handle)
{
	if (!measure_switches)
		return;
	uint32_t now = hal_micros();
	if (handle == task)
		off_cpu_us += now - switched_out_us;
	else
		switched_in_us = now;
}

static size_t task_result(uint8_t *out, size_t cap)
{
	const size_t record_size = BENCH_TASK_NAME_BYTES + 8;
	if (state != BENCH_DONE && state != BENCH_FAILED) {
		out[0] = DL_ST_BUSY;
		return 1;
	}
	unsigned count = preemptor_count;
	size_t reply_size = 2 + count * record_size;
	if (cap < reply_size) {
		out[0] = DL_ST_BAD_ARG;
		return 1;
	}
	out[0] = DL_ST_OK;
	out[1] = (uint8_t)count;
	for (unsigned i = 0; i < count; i++) {
		const bench_task_time_t *entry = &preemptors[i];
		uint8_t *record = out + 2 + i * record_size;
		memcpy(record, entry->name, BENCH_TASK_NAME_BYTES);
		for (unsigned j = 0; j < 4; j++) {
			record[BENCH_TASK_NAME_BYTES + j] = (uint8_t)(entry->worst_us >> (8u * j));
			record[BENCH_TASK_NAME_BYTES + 4 + j] = (uint8_t)(entry->late_us >> (8u * j));
		}
	}
	return reply_size;
}
#endif

// A phase can end without a context switch. Close that part of the radio
// slice before updating its label for the scheduler's switch-out hook.
void debuglink_codec2_radio_phase(codec2_radio_phase_t phase)
{
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	taskENTER_CRITICAL();
	if (measure_switches && phase != radio_phase) {
		uint32_t now = hal_micros();
		account_slice(radio_phase_names[radio_phase], now - switched_in_us);
		switched_in_us = now;
	}
	radio_phase = phase;
	taskEXIT_CRITICAL();
#else
	(void)phase;
#endif
}

static void reset_decoder(void)
{
	codec2_3200_decoder_reset(&decoder);
	frames = max_us = total_us = late_frames = 0;
	min_us = UINT32_MAX;
	worst_frame = worst_spectrum_us = worst_harmonics_us = worst_synthesis_us = 0;
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	worst_off_cpu_us = max_on_cpu_us = late_on_cpu_frames = 0;
	preemptor_count = 0;
	memset(preemptors, 0, sizeof preemptors);
#else
	worst_off_cpu_us = max_on_cpu_us = late_on_cpu_frames = UINT32_MAX;
#endif
}

static void decode_frame(const uint8_t *frame, int16_t *output)
{
	uint32_t spectrum = decoder.spectrum_us;
	uint32_t harmonics = decoder.harmonics_us;
	uint32_t synthesis = decoder.synthesis_us;
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	for (unsigned i = 0; i < preemptor_count; i++)
		preemptors[i].frame_us = 0;
	taskENTER_CRITICAL();
	off_cpu_us = 0;
	measure_switches = true;
#endif
	uint32_t start = hal_micros();
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	taskEXIT_CRITICAL();
#endif
	codec2_3200_decode(&decoder, frame, output);
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	taskENTER_CRITICAL();
	measure_switches = false;
#endif
	uint32_t elapsed = hal_micros() - start;
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
	taskEXIT_CRITICAL();
	uint32_t on_cpu_us = elapsed - off_cpu_us;
	if (on_cpu_us > max_on_cpu_us)
		max_on_cpu_us = on_cpu_us;
	late_on_cpu_frames += on_cpu_us >= FRAME_US;
	for (unsigned i = 0; i < preemptor_count; i++) {
		bench_task_time_t *entry = &preemptors[i];
		if (elapsed > max_us)
			entry->worst_us = entry->frame_us;
		if (elapsed >= FRAME_US)
			entry->late_us += entry->frame_us;
	}
#endif

	min_us = elapsed < min_us ? elapsed : min_us;
	if (elapsed > max_us) {
		max_us = elapsed;
		worst_frame = frames + 1;
		worst_spectrum_us = decoder.spectrum_us - spectrum;
		worst_harmonics_us = decoder.harmonics_us - harmonics;
		worst_synthesis_us = decoder.synthesis_us - synthesis;
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
		worst_off_cpu_us = off_cpu_us;
#endif
	}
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
	prepared_frames = FRAMES;
}

#ifdef RFOUNDRY_CODEC2_BENCH_PCM
static void encode_frame(const int16_t *input, uint8_t *frame)
{
	uint32_t start = hal_micros();
	codec2_3200_encode(&encoder, input, frame);
	uint32_t elapsed = hal_micros() - start;
	if (elapsed < enc_min_us)
		enc_min_us = elapsed;
	if (elapsed > enc_max_us)
		enc_max_us = elapsed;
	enc_total_us += elapsed;
	enc_late += elapsed >= FRAME_US;
}

static void encode_loopback(void)
{
	reset_decoder();
	codec2_3200_encoder_reset(&encoder);
	enc_min_us = UINT32_MAX;
	for (unsigned i = 0; i < PCM_FRAMES; i++) {
		uint8_t frame[CODEC2_3200_BYTES];
		uint32_t start = hal_micros();
		encode_frame(pcm_fixture[i], frame);
		decode_frame(frame, pcm[i]);
		uint32_t pipeline = hal_micros() - start;
		if (pipeline > max_pipeline_us)
			max_pipeline_us = pipeline;
		// The offline encoder can keep the idle watchdog task out for
		// many frames if it only yields for one tick.
		vTaskDelay(pdMS_TO_TICKS(AUDIO_BLOCK_MS));
	}
	prepared_frames = PCM_FRAMES;
}
#endif

static void time_callback(void)
{
	uint32_t now = hal_micros();
	if (have_callback) {
		uint32_t elapsed = now - last_callback_us;
		if (elapsed > max_callback_us)
			max_callback_us = elapsed;
		gaps += elapsed > FRAME_US + FRAME_US / 2;
	}
	last_callback_us = now;
	have_callback = true;
}

#ifdef RFOUNDRY_CODEC2_BENCH_PCM
static void record_block(const int16_t *mic, int16_t *speaker, void *ctx)
{
	static mic_block_t block;	// the audio task's stack is small
	(void)ctx;
	block.at_us = hal_micros();
	memcpy(block.pcm, mic, sizeof block.pcm);
	memset(speaker, 0, sizeof block.pcm);
	if (mic_seen >= MIC_SETTLE_BLOCKS + mic_target)
		return;
	time_callback();
	if (mic_seen++ >= MIC_SETTLE_BLOCKS && xQueueSend(mic_queue, &block, 0) != pdTRUE)
		mic_lost++;
}

static bool record(void)
{
	static mic_block_t block;
	const hal_audio_t *audio = board.audio;
	const uint16_t gain = radio_mic_pcm_q8();

	reset_decoder();
	codec2_3200_encoder_reset(&encoder);
	enc_min_us = UINT32_MAX;
	miclimit_reset(&mic_limit, gain);
	have_callback = false;
	if (!mic_queue)
		mic_queue = RTOS_QUEUE(MIC_QUEUE_BLOCKS, sizeof(mic_block_t));
	xQueueReset(mic_queue);
	if (!audio->start(record_block, NULL))
		return false;
	bool ok = true;
	while (mic_frames + mic_lost < mic_target) {
		if (xQueueReceive(mic_queue, &block, pdMS_TO_TICKS(1000)) != pdTRUE) {
			// The last blocks can be lost ones: no more come then.
			ok = mic_frames + mic_lost >= mic_target;
			break;
		}
		miclimit_block(&mic_limit, gain, block.pcm, block.pcm, CODEC2_3200_SAMPLES);
		encode_frame(block.pcm, recorded[mic_frames]);
		uint32_t latency = hal_micros() - block.at_us;
		if (latency > max_latency_us)
			max_latency_us = latency;
		mic_frames++;
	}
	audio->stop();
	return ok && mic_frames != 0;
}
#endif

static void play_block(const int16_t *mic, int16_t *speaker, void *ctx)
{
	(void)mic;
	(void)ctx;
	if (played >= stream_frames) {
		memset(speaker, 0, sizeof pcm[0]);
		return;
	}

	time_callback();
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

	decode_frame(live_source[i % live_source_frames], block);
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
	stream_frames = live_repeats ? live_source_frames * live_repeats : prepared_frames;
	unsigned primed = 0;

	if (live_repeats) {
		prepared_frames = 0;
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
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
		if (state == BENCH_TIMING && mic_target)
			ok = record();
		else if (state == BENCH_TIMING && loopback)
			encode_loopback();
		else
#endif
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

// count: the repeats of live playback, the seconds of a recording
static uint8_t start(uint8_t mode, uint8_t count)
{
	tx_limit_info_t tx;
	tx_limit_get(&tx, NULL, 0);
	if (!tx.block || radio_get_state() != RS_IDLE)
		return DL_ST_REFUSED;
	if (state == BENCH_TIMING || state == BENCH_PLAYING)
		return DL_ST_BUSY;
	bool recording = mode == DL_PROBE_CODEC2_MIC;
	bool playback = mode == DL_PROBE_CODEC2_PLAYBACK || mode == DL_PROBE_CODEC2_LIVE ||
			mode == DL_PROBE_CODEC2_MIC_PLAY;
	if ((playback || recording) &&
	    (!board.audio || !board.audio->start || !board.audio->stop || !board.audio->speaker_pcm))
		return DL_ST_UNAVAILABLE;
	if (mode == DL_PROBE_CODEC2_PLAYBACK && !prepared_frames)
		return DL_ST_UNAVAILABLE;
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	if (mode == DL_PROBE_CODEC2_MIC_PLAY && !mic_frames)
		return DL_ST_UNAVAILABLE;
#endif
	if (!task)
		RTOS_TASK(codec2_bench_task, "codec2", STACK_WORDS, NULL, BENCH_TASK_PRIORITY, &task);
	if (!playback) {
		prepared_frames = 0;
		played = gaps = max_callback_us = 0;
	}
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	if (mode != DL_PROBE_CODEC2_PLAYBACK && mode != DL_PROBE_CODEC2_MIC_PLAY) {
		loopback = mode == DL_PROBE_CODEC2_LOOPBACK || recording;
		enc_min_us = enc_max_us = enc_total_us = enc_late = max_pipeline_us = 0;
		// Anything that prepares PCM overwrites the recording.
		mic_target = recording ? count * 1000u / AUDIO_BLOCK_MS : 0;
		if (!playback) {
			mic_frames = mic_seen = mic_lost = max_latency_us = 0;
			miclimit_reset(&mic_limit, 0);
		}
	}
#endif
	live_source = fixture;
	live_source_frames = FRAMES;
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	if (mode == DL_PROBE_CODEC2_MIC_PLAY) {
		live_source = (const uint8_t (*)[CODEC2_3200_BYTES])recorded;
		live_source_frames = mic_frames;
	}
#endif
	live_repeats = playback ? count : 0;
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
		else if (len == 2 && req[1] == DL_PROBE_CODEC2_LOOPBACK) {
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
			out[0] = start(req[1], 0);
#else
			out[0] = DL_ST_UNAVAILABLE;
#endif
		} else if (len == 3 && req[1] == DL_PROBE_CODEC2_LIVE &&
			 req[2] >= 1u && req[2] <= DL_PROBE_CODEC2_MAX_REPEATS)
			out[0] = start(req[1], req[2]);
		else if ((len == 3 && req[1] == DL_PROBE_CODEC2_MIC &&
			  req[2] >= 1u && req[2] <= DL_PROBE_CODEC2_MAX_MIC_S) ||
			 (len == 2 && req[1] == DL_PROBE_CODEC2_MIC_PLAY)) {
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
			out[0] = start(req[1], len == 3 ? req[2] : 1);
#else
			out[0] = DL_ST_UNAVAILABLE;
#endif
		}
		return 1;
	}
	if (req[0] == DL_PROBE_OP_CODEC2_TASKS) {
		out[0] = DL_ST_BAD_ARG;
		if (len != 1)
			return 1;
#ifdef RFOUNDRY_CODEC2_TASK_TRACE
		return task_result(out, cap);
#else
		out[0] = DL_ST_UNAVAILABLE;
		return 1;
#endif
	}
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
	uint32_t results[34] = { 0 };
#else
	uint32_t results[21] = { 0 };
#endif
	const size_t reply_size = 2 + sizeof results;
	if (len != 1 || cap < reply_size) {
		out[0] = DL_ST_BAD_ARG;
		return 1;
	}
	out[0] = DL_ST_OK;
	uint8_t snapshot = state;
	out[1] = snapshot;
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
		results[14] = worst_frame;
		results[15] = worst_spectrum_us;
		results[16] = worst_harmonics_us;
		results[17] = worst_synthesis_us;
		results[18] = worst_off_cpu_us;
		results[19] = max_on_cpu_us;
		results[20] = late_on_cpu_frames;
#ifdef RFOUNDRY_CODEC2_BENCH_PCM
		if (loopback) {
			results[21] = enc_min_us;
			results[22] = enc_max_us;
			results[23] = enc_total_us;
			results[24] = enc_late;
			results[25] = max_pipeline_us;
			results[26] = encoder.pitch_us;
			results[27] = encoder.lpc_us;
			results[28] = encoder.pack_us;
		}
		results[29] = mic_frames;
		results[30] = mic_lost;
		results[31] = max_latency_us;
		results[32] = mic_limit.peak_in;
		results[33] = mic_limit.peak_out;
#endif
	}
	for (unsigned i = 0; i < sizeof results / sizeof results[0]; i++) {
		for (unsigned j = 0; j < 4; j++) {
			out[2 + 4 * i + j] = (uint8_t)(results[i] >> (8u * j));
		}
	}
	return reply_size;
}
#endif
