// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 frames (docs/spec/m17.md): the link setup frame and the stream frame with its link information channel (LICH),
// with their CRC, convolutional and Golay codes, puncturing, interleaving and randomizer.
//
// A frame is 192 symbols (384 bits, 40 ms at 4800 symbols/s): an 8-symbol sync, then 368 coded bits. Buffers hold a
// frame as on air, packed dibits (hal_air.h). No RTOS or board call: the host tests run all of it.
#ifndef RFOUNDRY_M17_H
#define RFOUNDRY_M17_H

#include <stdbool.h>
#include <stdint.h>

#define M17_FRAME_SYMS		192
#define M17_FRAME_BYTES		(M17_FRAME_SYMS / 4)
#define M17_SYNC_SYMS		8
#define M17_SYNC_BYTES		2
#define M17_PAYLOAD_BITS	368

#define M17_SYNC_LSF		0x55F7u
#define M17_SYNC_STREAM		0xFF5Du		// the LSF sync inverted: polarity can't be told from a sync
#define M17_SYNC_PACKET		0x75FFu
#define M17_SYNC_BERT		0xDF55u

// ── Link setup ──
#define M17_ADDR_BYTES		6
#define M17_META_BYTES		14
#define M17_LSF_BYTES		30		// the link setup data and its CRC

// TYPE
#define M17_TYPE_STREAM		0x0001u		// else packet mode
#define M17_TYPE_DATA_POS	1		// data type, two bits (stream mode)
#define M17_TYPE_CRYPT_POS	3		// encryption type, two bits
#define M17_TYPE_SUB_POS	5		// encryption subtype, or the META type without encryption, two bits
#define M17_TYPE_CAN_POS	7		// channel access number, four bits
#define M17_TYPE_SIGNED		0x0800u
#define M17_DATA_VOICE		2u		// Codec 2 at 3200 bit/s
#define M17_CRYPT_NONE		0u
#define M17_META_CALLSIGNS	2u		// META type: a repeater's or gateway's extended callsigns

typedef struct {
	uint8_t dst[M17_ADDR_BYTES], src[M17_ADDR_BYTES];	// encoded addresses, as on air
	uint16_t type;
	uint8_t meta[M17_META_BYTES];
} m17_lsf_t;

uint16_t m17_crc(const uint8_t *p, uint16_t len);
// The 30 bytes on air, the CRC appended
void m17_lsf_pack(const m17_lsf_t *l, uint8_t out[M17_LSF_BYTES]);
// False with a wrong CRC (l untouched)
bool m17_lsf_unpack(const uint8_t in[M17_LSF_BYTES], m17_lsf_t *l);

// ── Frames ──
#define M17_FN_LAST		0x8000u		// the frame number's bit of a stream's last frame
#define M17_FN_MAX		0x7FFFu		// 0 follows
#define M17_STREAM_BYTES	16		// two Codec 2 3200 frames
#define M17_LICH_BYTES		6
#define M17_LICH_CHUNKS		6

// The decoders' memory, the caller's: Viterbi decisions and soft bits of the longest block (the link setup frame)
typedef struct {
	uint16_t dec[244];
	int8_t soft[488];
} m17_fec_work_t;

typedef struct {
	uint8_t lich[M17_LICH_BYTES];
	bool lich_ok;		// false: a Golay word was lost, lich is not to be used
	uint8_t lich_errs;	// bits the Golay code corrected
	uint16_t fn;		// M17_FN_LAST included
	uint8_t data[M17_STREAM_BYTES];
	int errs;		// bits the convolutional code corrected: nothing else tells a bad frame number or payload
} m17_stream_t;

void m17_frame_lsf(uint8_t frame[M17_FRAME_BYTES], const uint8_t lsf[M17_LSF_BYTES]);
// Stream frame fn: the LICH carries chunk `chunk` (0..5) of lsf
void m17_frame_stream(uint8_t frame[M17_FRAME_BYTES], const uint8_t lsf[M17_LSF_BYTES], uint8_t chunk, uint16_t fn,
		      const uint8_t data[M17_STREAM_BYTES]);
// 40 ms before a link setup frame, and the 40 ms end of transmission marker
void m17_frame_preamble(uint8_t frame[M17_FRAME_BYTES]);
void m17_frame_eot(uint8_t frame[M17_FRAME_BYTES]);

// hard: the frame (M17_FRAME_BYTES); soft: one value per symbol (AIR_SOFT_OUTER at +3), or NULL. The sync isn't looked
// at. lsf_get returns the bits corrected (0..), or -1 when the CRC failed
int m17_lsf_get(const uint8_t *hard, const int8_t *soft, m17_fec_work_t *w, uint8_t lsf[M17_LSF_BYTES]);
void m17_stream_get(const uint8_t *hard, const int8_t *soft, m17_fec_work_t *w, m17_stream_t *s);

// ── Late entry: the link setup data collected from the LICHs of a stream ──
typedef struct {
	uint8_t lsf[M17_LSF_BYTES];
	uint8_t have;		// a bit per chunk
} m17_lich_t;

void m17_lich_reset(m17_lich_t *c);
// Takes a good frame's LICH. True when lsf is whole and its CRC is right. The newest copy of each chunk counts, so a
// META that changes between superframes gives false until all of its chunks are in
bool m17_lich_add(m17_lich_t *c, const uint8_t lich[M17_LICH_BYTES]);

#endif
