#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Print the soft modem's M17 receive filter (core/air/air_softmodem.c, m17_rx) as a C table.

The taps are the least squares fit over the whole receive chain: random symbols through M17's transmit pulse (root
raised cosine 0.5), a receive path that ends at 3.2 kHz, an 8 kHz tap and the soft modem's own interpolator (read from
the C file). They minimize the distance of the symbols from their levels with noise added, half of it white and half
rising with frequency as a discriminator's does. Without the noise the fit would lift the top of the band, where a
discriminator has little but noise. A little noise added behind the interpolator keeps the taps small where the chain
passes nothing.

Usage: python3 tools/air_rx_filter.py [--compare]     (needs numpy)
--compare: symbol errors of the filter, the 3-sample integrate and dump and a matched filter, on other noise
"""
import re
import sys
from pathlib import Path

import numpy as np

SRC = Path(__file__).resolve().parent.parent / "core/air/air_softmodem.c"
RATE = 4800
FS = 96000              # the model's rate: 20 samples a symbol
SYMS = 24000
TAPS = 31
EDGE_HZ = 3200          # the receive path's -3 dB point
NOISE = 0.4             # rms in 0-2400 Hz, in symbol levels (the outer level is 3)
RIDGE = 0.1             # white noise after the interpolator, rms in symbol levels
GUARD = 100


def interpolator():
    text = SRC.read_text(encoding="utf-8")
    body = text[text.index("static const int16_t interp["):]
    body = body[body.index("{") + 1:body.index("};")]
    return np.array([int(v) for v in re.findall(r"-?\d+", body)]).reshape(12, 8) / 16384


def rrc(f):
    x = np.clip(np.abs(f) / RATE, 0.25, 0.75)
    return np.sqrt(np.clip(0.5 + 0.5 * np.cos(np.pi * (x - 0.25) / 0.5), 0, 1))


class Chain:
    def __init__(self, seed, edge):
        self.rng = np.random.default_rng(seed)
        self.edge = edge
        self.interp = interpolator()
        self.levels = self.rng.choice([-3, -1, 1, 3], SYMS)
        self.f = np.fft.fftfreq(SYMS * 20, 1 / FS)
        x = np.zeros(SYMS * 20)
        x[::20] = self.levels * 20
        self.signal = np.fft.fft(x) * rrc(self.f)

    def noise(self, rising):
        w = np.fft.fft(self.rng.standard_normal(SYMS * 20))
        if rising:
            w = w * np.abs(self.f) / 2400
        return w / np.std(np.fft.ifft(w * (np.abs(self.f) < 2400)).real)

    def receive(self, spectrum):
        """Through the path, the tap and the interpolator: five samples a symbol."""
        path = (np.abs(self.f) < 4000) / np.sqrt(1 + (np.abs(self.f) / self.edge) ** 20)
        tap = np.fft.ifft(spectrum * path).real[::12]
        out = np.zeros(3 * len(tap))
        for k in range(3):
            out[k::3] = sum(self.interp[4 * k][t] * np.roll(tap, t) for t in range(8))
        return out

    def rows(self, z, delay):
        at = np.arange(GUARD, SYMS - GUARD) * 5 + delay
        return np.stack([z[at + j - TAPS // 2] for j in range(TAPS)], 1)

    def delay(self, z):
        at = np.arange(GUARD, SYMS - GUARD) * 5
        return int(np.argmax([np.dot(z[at + d], self.sent()) for d in range(15)]))

    def sent(self):
        return self.levels[GUARD:SYMS - GUARD]


def fit():
    c = Chain(1, EDGE_HZ)
    z = c.receive(c.signal)
    d = c.delay(z)
    a, want = c.rows(z, d), c.sent()
    m = a.T @ a + RIDGE ** 2 * len(want) * np.eye(TAPS)
    for rising in (False, True):
        n = c.rows(c.receive(c.noise(rising)), d)
        m = m + NOISE ** 2 / 2 * (n.T @ n)
    h = np.linalg.solve(m, a.T @ want)
    h = (h + h[::-1]) / 2           # symmetric: linear phase
    h *= np.dot(want, want) / np.dot(a @ h, want)
    return [int(v) for v in np.round(h * 16384)]


def compare(h):
    k = (np.arange(TAPS) - TAPS // 2) / 5
    f = np.linspace(-3600, 3600, 7201)
    matched = np.array([np.sum(rrc(f) * np.cos(2 * np.pi * f / RATE * t)) for t in k])
    box = (np.abs(k) < 0.3) / 3
    for edge in (3900, 3200, 2700):
        c = Chain(2, edge)
        z = c.receive(c.signal)
        d = c.delay(z)
        a, want = c.rows(z, d), c.sent()
        for rising in (False, True):
            n = c.rows(c.receive(c.noise(rising)), d)
            res = []
            for name, taps in (("integrate and dump", box), ("matched", matched), ("this filter", np.array(h))):
                y = (a + 0.4 * n) @ taps
                y = y * np.dot(want, want) / np.dot(y, want)
                res.append(f"{name} {100 * np.mean(np.clip(2 * np.round((y + 3) / 2) - 3, -3, 3) != want):.2f} %")
            print(f"path to {edge} Hz, {'rising' if rising else 'white'} noise: " + ", ".join(res))


def main():
    h = fit()
    if "--compare" in sys.argv[1:]:
        compare(h)
        return
    rows = [", ".join(str(v) for v in h[i:i + 16]) for i in range(0, TAPS, 16)]
    print("static const int16_t m17_rx[FIR_TAPS] = {\n\t" + ",\n\t".join(rows) + ",\n};")


if __name__ == "__main__":
    main()
