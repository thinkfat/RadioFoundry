// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 in the codeplug (core/m17/m17_codeplug.c, docs/spec/m17-codeplug.md) on a simulated NOR flash, in a build without
// YSF: the shared vectors (tests/vectors/channel-modes.txt, also read by the Codeplug Editor's tests), a channel from its
// tag and written from the radio, and the callsign from YSF's record
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_records.h"
#include "codeplug/codeplug_tag.h"
#include "m17/m17_codeplug.h"
#include "ysf/ysf_codeplug.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures, counted;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

static bool fits = true;	// the board's air interface (core/radio/radio_m17.c in the firmware)
bool radio_m17_fits(void) { return fits; }

#define FLASH_SIZE	0x200000u
static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};
static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 900000000, true } };
const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash };

static int unhex(const char *s, uint8_t *out, int max)
{
	int n = 0;

	for (; strcmp(s, "-") != 0 && s[0] && s[1] && n < max; s += 2) {
		char b[3] = { s[0], s[1], 0 };
		out[n++] = (uint8_t)strtoul(b, NULL, 16);
	}
	return n;
}

static uint8_t h(const char *s) { return (uint8_t)strtoul(s, NULL, 16); }
static const char *text(const char *s) { return strcmp(s, "-") == 0 ? "" : s; }

static void test_vectors(void)
{
	FILE *f = fopen("../vectors/channel-modes.txt", "r");
	char line[256];

	CHECK(f != NULL);
	while (f != NULL && fgets(line, sizeof line, f) != NULL) {
		char *w[8] = { 0 }, *rest = NULL;
		uint8_t b[64];
		int n = 0;

		line[strcspn(line, "\r\n")] = '\0';
		for (char *p = strtok_r(line, " ", &rest); p != NULL && n < 8; p = strtok_r(NULL, " ", &rest))
			w[n++] = p;
		if (n == 5 && strcmp(w[0], "m17chan") == 0) {
			m17_chan_t c;

			m17_chan_decode(b, unhex(w[1], b, sizeof b), &c);
			CHECK(c.tx_can == h(w[2]) && c.rx_can == h(w[3]) && strcmp(c.dst, text(w[4])) == 0);
			counted++;
		} else if (n == 5 && strcmp(w[0], "m17enc") == 0) {
			m17_chan_t c = { .tx_can = h(w[1]), .rx_can = h(w[2]) };
			uint8_t e[M17_CP_CHAN_LEN];

			strcpy(c.dst, text(w[3]));
			m17_chan_encode(&c, e);
			CHECK(unhex(w[4], b, sizeof b) == (int)M17_CP_CHAN_LEN && memcmp(e, b, sizeof e) == 0);
			counted++;
		}
	}
	if (f != NULL)
		fclose(f);
	CHECK(counted >= 15);
}

static void test_channel(void)
{
	channel_t c = { .name = "M17", .rx_hz = 433475000, .tx_hz = 433475000, .mode = RADIO_MODE_M17, .color_code = 1,
			.timeslot = 1, .power = CODEPLUG_POWER_DEFAULT, .system = CODEPLUG_SYSTEM_NONE }, r;
	m17_chan_t mc = { .tx_can = 5, .rx_can = M17_CP_CAN_ANY, .dst = "N0CALL" }, back;
	codeplug_tag_t t;

	CHECK(m17_chan_save(10, &c, &mc));
	CHECK(codeplug_channel(10, &r) && r.kind == CODEPLUG_KIND_M17 && !r.rx_only && codeplug_kind_built(r.kind));
	CHECK(!strcmp(codeplug_kind_name(r.kind), "M17"));
	CHECK(m17_chan_load(10, &r, &back) && back.tx_can == 5 && back.rx_can == M17_CP_CAN_ANY && !strcmp(back.dst, "N0CALL"));
	fits = false;
	CHECK(!codeplug_kind_built(r.kind));
	fits = true;
	// Written again over an M17 channel: the block's bytes from a later version stay
	uint8_t blk[M17_CP_CHAN_LEN + 2];
	uint8_t raw[sizeof blk + CODEPLUG_TAG_HEAD_MAX];

	CHECK(codeplug_tag_read(10, &t));
	m17_chan_encode(&mc, blk);
	blk[M17_CP_CHAN_LEN] = 0xAA;
	blk[M17_CP_CHAN_LEN + 1] = 0xBB;
	CHECK(codeplug_tag_write(10, "M17", &t, blk, sizeof blk));
	strcpy(mc.dst, "");
	mc.rx_can = 3;
	r.rx_only = true;
	CHECK(m17_chan_save(10, &r, &mc) && codeplug_channel(10, &r) && r.rx_only && m17_chan_load(10, &r, &back));
	CHECK(back.dst[0] == '\0' && back.rx_can == 3 && codeplug_tag_params(10, &r, raw, sizeof blk) == (int)sizeof blk);
	CHECK(raw[M17_CP_CHAN_LEN] == 0xAA && raw[M17_CP_CHAN_LEN + 1] == 0xBB);
	// Without the tag: the safe stand-in, which never transmits
	codeplug_tag_remove(10);
	CHECK(codeplug_channel(10, &r) && r.kind == CODEPLUG_KIND_NONE && r.mode == RADIO_MODE_DMR && r.rx_only);
	CHECK(!m17_chan_load(10, &r, &back));
}

static void test_callsign(void)
{
	ysf_radio_t r = { "N0CALL/P" };
	uint8_t rec[YSF_CP_CALL_LEN];

	ysf_radio_encode(&r, rec);
	CHECK(codeplug_kv_set((uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_YSF), rec, sizeof rec));
	memset(&r, 0, sizeof r);
	ysf_radio_load(&r);
	CHECK(!strcmp(r.callsign, "N0CALL/P"));
}

int main(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
	test_vectors();
	test_channel();
	test_callsign();
	printf("# m17CodeplugTest %s (%d vectors, %d failures)\n", failures ? "FAILED" : "PASSED", counted, failures);
	return failures != 0;
}
