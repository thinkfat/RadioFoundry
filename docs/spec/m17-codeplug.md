<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# M17 in the codeplug

The stored records of M17 channels, on the generic layer of [channel-modes.md](channel-modes.md). The firmware's codec is
`core/m17/m17_codeplug.c` (`CONFIG_M17`). The radio core runs a channel of kind 104 where the build has `CONFIG_M17` and the
board's air interface carries M17 ([m17.md](m17.md) 9); elsewhere it is parked ([channel-modes.md](channel-modes.md) 6).

| Id | Kind | System type |
|---|---|---|
| 104 (0x68) | M17 | none |

## 1. Our callsign

M17 has no radio-wide record. It sends the callsign of the YSF record ([ysf-codeplug.md](ysf-codeplug.md) 1), so that an
operator enters it once. That field holds ten characters and an M17 address nine: a callsign of ten counts as none, and M17
doesn't transmit. A build without YSF reads and writes the same record.

## 2. Channel (kind 104)

The tag ([channel-modes.md](channel-modes.md) 2): no system, flag bit 0 transmit allowed. The parameter block:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Transmit access number, 0-15. Above 15 reads as 0 |
| 1 | 1 | Receive access number, 0-15; 0xFF = any. Another value reads as 0 |
| 2 | 9 | Destination, text padded with NUL: a callsign, `@ALL`, or `#` and up to eight characters ([m17.md](m17.md) 6). Empty: `@ALL`. Written in upper case |

A zeroed block, or none, calls `@ALL` with access number 0 and hears access number 0. A destination that holds a byte outside
0x21-0x7E reads as `?`. That has no address, so PTT is refused: a damaged destination never becomes a call to everyone.

The base record carries:

| Record field | Use |
|---|---|
| Name, RX and TX frequency, power, TX time-out, scan skip | As any channel |
| Contact, RX group list, per-channel DMR ID, color code, timeslot | Kept, not read: M17 names its caller and us by callsign |
| Mode, receive only | DMR, receive only, always (the safe stand-in) |

An M17 channel the radio saves is written as [channel-modes.md](channel-modes.md) 2.4 gives. The VFO, or a channel whose mode
was changed for now, takes its block from the M17 settings in force. A channel that is M17 already keeps the rest of its tag.

## 3. Sharing

A zone share carries an M17 channel's tag as it is ([zone-share.md](zone-share.md) 4.2). The callsign is never shared.
