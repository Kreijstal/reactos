#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify raw SBC payloads from the two peers in the dual_audio test."""

import array
import math
import subprocess
import sys

RATE = 48000


def amplitude(samples, frequency):
    # Correlate with one tone over an integer number of cycles of both
    # frequencies. The starting phase depends on the SBC codec delay.
    step = math.tau * frequency / RATE
    x = sum(s * math.cos(i * step) for i, s in enumerate(samples))
    y = sum(s * math.sin(i * step) for i, s in enumerate(samples))
    return 2 * math.hypot(x, y) / len(samples)


def verify(path, expected, other):
    pcm = subprocess.check_output([
        "ffmpeg", "-nostdin", "-xerror", "-v", "error", "-f", "sbc", "-i", path,
        "-t", "12", "-f", "s16le", "-ac", "1", "-ar", str(RATE), "pipe:1",
    ])
    samples = array.array("h", pcm)
    if sys.byteorder == "big":
        samples.byteswap()
    active = [i for i, sample in enumerate(samples) if abs(sample) > 300]
    if not active:
        sys.exit(f"{path} has no test signal")
    duration = (active[-1] - active[0] + 1) / RATE
    if abs(duration - 0.500) > 0.002:
        sys.exit(f"{path} has a signal duration of {duration:.4f} s")
    start = active[0] + RATE // 20
    window = samples[start:start + RATE * 2 // 5]
    signal = amplitude(window, expected)
    leakage = amplitude(window, other)
    if signal < 300 or signal < 10 * leakage:
        sys.exit(f"{path} expected {expected} Hz, got amplitudes {signal:.1f} and {leakage:.1f}")
    print(f"PASS {path}  {expected} Hz  {duration:.4f} s")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("Provide two raw SBC captures in the same order as dual_audio.exe")
    verify(sys.argv[1], 500, 375)
    verify(sys.argv[2], 375, 500)
