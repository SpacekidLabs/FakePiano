#!/usr/bin/env python3
"""Print lightweight spectral metrics for a 32-bit float reference WAV.

This developer utility intentionally depends only on NumPy. It understands the
stereo float WAV emitted by AdditivePianoRender; it is not a general WAV reader.
"""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

import numpy as np


def read_float_wav(path: Path) -> tuple[int, np.ndarray]:
    contents = path.read_bytes()
    if contents[:4] != b"RIFF" or contents[8:12] != b"WAVE":
        raise ValueError(f"{path} is not a RIFF/WAVE file")

    position = 12
    channels = sample_rate = bits = None
    audio = None
    while position + 8 <= len(contents):
        chunk_id = contents[position : position + 4]
        chunk_size = struct.unpack_from("<I", contents, position + 4)[0]
        chunk = contents[position + 8 : position + 8 + chunk_size]
        if chunk_id == b"fmt ":
            _, channels, sample_rate = struct.unpack_from("<HHI", chunk, 0)
            bits = struct.unpack_from("<H", chunk, 14)[0]
        elif chunk_id == b"data":
            audio = chunk
        position += 8 + chunk_size + (chunk_size & 1)

    if channels != 2 or bits != 32 or audio is None or sample_rate is None:
        raise ValueError("expected a stereo 32-bit float WAV")
    return sample_rate, np.frombuffer(audio, dtype="<f4").reshape(-1, channels)


def window_metrics(audio: np.ndarray, sample_rate: int, start: float, end: float) -> str:
    signal = audio[int(start * sample_rate) : int(end * sample_rate)]
    rms = np.sqrt(np.mean(signal * signal))
    peak = np.max(np.abs(signal))
    window = np.hanning(len(signal))[:, None]
    spectrum = np.sum(np.abs(np.fft.rfft(signal * window, axis=0)) ** 2, axis=1)
    frequencies = np.fft.rfftfreq(len(signal), 1.0 / sample_rate)
    audible = (frequencies >= 30.0) & (frequencies <= 8000.0)
    centroid = np.sum(frequencies[audible] * spectrum[audible]) / np.sum(spectrum[audible])
    high = (frequencies >= 4000.0) & (frequencies <= 8000.0)
    high_ratio = np.sum(spectrum[high]) / np.sum(spectrum[audible])
    high_power = spectrum[high] + 1e-30
    high_flatness = np.exp(np.mean(np.log(high_power))) / np.mean(high_power)
    pitch_band = (frequencies >= 200.0) & (frequencies <= 330.0)
    fundamental = frequencies[pitch_band][np.argmax(spectrum[pitch_band])]
    return (
        f"rms={rms:.7f} peak={peak:.5f} centroid={centroid:.1f}Hz "
        f"4-8k={10.0 * np.log10(max(high_ratio, 1e-20)):.1f}dB "
        f"flatness={10.0 * np.log10(max(high_flatness, 1e-20)):.1f}dB "
        f"f0={fundamental:.2f}Hz"
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("wav", type=Path)
    args = parser.parse_args()
    sample_rate, audio = read_float_wav(args.wav)
    print(f"sampleRate={sample_rate} channels={audio.shape[1]} frames={len(audio)}")

    windows = {
        "quiet_attack": (0.500, 0.521),
        "medium_attack": (2.200, 2.221),
        "strong_attack": (3.800, 3.821),
        "quiet": (0.54, 1.35),
        "medium": (2.24, 3.05),
        "strong": (3.84, 4.18),
        "chord": (6.20, 6.90),
        "pedal_tail": (8.00, 8.90),
    }
    for name, (start, end) in windows.items():
        print(f"{name:11s} {window_metrics(audio, sample_rate, start, end)}")

    left, right = audio[:, 0], audio[:, 1]
    correlation = np.corrcoef(left, right)[0, 1]
    side_rms = np.sqrt(np.mean(((left - right) * 0.5) ** 2))
    mid_rms = np.sqrt(np.mean(((left + right) * 0.5) ** 2))
    print(f"stereo      correlation={correlation:.5f} sideRms={side_rms:.7f} midRms={mid_rms:.7f}")


if __name__ == "__main__":
    main()
