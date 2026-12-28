// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The M17 mode module of the Codeplug Editor (docs/spec/m17-codeplug.md): kind 104 (0x68) on the channel-mode layer
// (channelmodes.js). Bytes to fields and back, and the fields the pages show, as data. M17 names its caller and its
// target by callsign: no contacts. Ours is the one of the YSF record (mode_ysf.js), so this module has none.

import { u8, grow } from "./modebytes.js";

export const CAN_MAX = 15, CAN_ANY = 0xff, DST_LEN = 9;
// What has an M17 address (docs/spec/m17.md 6); "" is @ALL
const DST_RE = /^(@ALL|#[0-9A-Z/.-]{1,8}|[0-9A-Z/.-]{1,9})?$/;

const upper = (s) => String(s ?? "").trim().toUpperCase();

export function decodeChan(b) {
	const tx = u8(b, 0), rx = u8(b, 1);
	let dst = "";
	for (let i = 0; i < DST_LEN && u8(b, 2 + i) !== 0; i++) {
		const c = u8(b, 2 + i);
		if (c <= 0x20 || c > 0x7e) {
			dst = "?";	// no address: the radio refuses PTT, it never calls everyone instead
			break;
		}
		dst += String.fromCharCode(c);
	}
	return { dst: dst.toUpperCase(), txCan: tx <= CAN_MAX ? tx : 0, rxCan: rx <= CAN_MAX || rx === CAN_ANY ? rx : 0 };
}

export function encodeChan(p, prev = null) {
	const v = grow(prev, 2 + DST_LEN), dst = upper(p.dst);
	v[0] = p.txCan >= 0 && p.txCan <= CAN_MAX ? p.txCan : 0;
	v[1] = (p.rxCan >= 0 && p.rxCan <= CAN_MAX) || p.rxCan === CAN_ANY ? p.rxCan : 0;
	for (let i = 0; i < DST_LEN; i++) v[2 + i] = i < dst.length ? dst.charCodeAt(i) : 0;
	return v;
}

const cans = () => Array.from({ length: CAN_MAX + 1 }, (_, i) => [i, String(i)]);

export const m17Kind = {
	id: 104,
	feature: "M17",
	systemType: null,
	contacts: false,
	ownFreqs: true,
	defaultTx: true,
	recordFields: [],
	flags: {},
	newParams: () => ({ dst: "", txCan: 0, rxCan: 0 }),
	decode: decodeChan,
	encode: encodeChan,
	fields: () => [
		{ key: "dst", label: "editor.m17.dst", type: "text", help: "editor.m17.dst_help" },
		{ key: "txCan", label: "editor.m17.tx_can", type: "select", options: cans },
		{ key: "rxCan", label: "editor.m17.rx_can", type: "select", options: () => [...cans(), [CAN_ANY, "editor.m17.can_any"]] },
	],
	validate(c, p, problem) {
		if (!DST_RE.test(upper(p.dst))) problem.err("dst", "m17_dst");
	},
};
