#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Write a small 16-bit PCM WAV for the waveform viewer."""

import argparse
import math
import struct
import wave
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", nargs="?", type=Path, default=Path("demo.wav"))
    args = parser.parse_args()

    rate = 16000
    # Leave gaps between notes so the envelope has visible breaks.
    notes = (220, 277, 330, 440)
    samples = bytearray(2 * rate * len(notes))
    for note, hz in enumerate(notes):
        for frame in range(3 * rate // 4):
            t = frame / rate
            envelope = min(1.0, 40 * t) * (1.0 - t / 0.75)
            sample = round(24000 * envelope * math.sin(math.tau * hz * t))
            struct.pack_into("=h", samples, 2 * (note * rate + frame), sample)

    with args.output.open("wb") as output, wave.open(output, "wb") as wav:
        wav.setparams((1, 2, rate, 0, "NONE", "not compressed"))
        wav.writeframes(samples)

if __name__ == "__main__":
    main()
