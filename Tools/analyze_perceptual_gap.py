#!/usr/bin/env python3
"""Report the provisional v0.6 waveguide/hybrid perceptual gap.

Expected inputs are the deterministic AdditivePianoRender ``--organic-probe``
and ``--range-probe`` stereo float WAVs.  The target intervals in this file are
internal design hypotheses derived from the v0.5 audit.  They are not acoustic-
piano standards and are deliberately non-gating: a valid analysis always exits
zero, regardless of whether a metric sits inside a provisional interval.

This read-only utility depends only on NumPy and never modifies either input.
"""

from __future__ import annotations

import argparse
import math
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

import numpy as np


SAMPLE_EPSILON = 1.0e-30
MIDDLE_C_HZ = 261.625565
MIDDLE_C_SEARCH = (245.0, 278.0)
INHARMONICITY = 0.000065
LONG_NOTE_ON = 9.50
REPEATED_ONSETS = tuple(0.50 + 1.05 * index for index in range(8))
RANGE_EVENTS = (
    (36, 0.50),
    (48, 2.15),
    (60, 3.80),
    (72, 5.45),
    (84, 7.10),
    (96, 8.75),
)


@dataclass(frozen=True)
class Probe:
    path: Path
    sample_rate: int
    audio: np.ndarray


@dataclass(frozen=True)
class Target:
    low: float | None = None
    high: float | None = None


@dataclass(frozen=True)
class Metric:
    key: str
    value: float
    unit: str = ""
    precision: int = 3
    target: Target | None = None


@dataclass(frozen=True)
class DecayFit:
    slope_db_per_second: float
    r_squared: float
    residual_std_db: float


@dataclass(frozen=True)
class StereoMetrics:
    correlation: float
    side_mid_db: float
    ild_db: float
    ild_motion_db: float


def read_float_wav(path: Path) -> tuple[int, np.ndarray]:
    contents = path.read_bytes()
    if contents[:4] != b"RIFF" or contents[8:12] != b"WAVE":
        raise ValueError(f"{path} is not a RIFF/WAVE file")

    position = 12
    format_tag = channels = sample_rate = bits = None
    audio_bytes = None
    while position + 8 <= len(contents):
        chunk_id = contents[position : position + 4]
        chunk_size = struct.unpack_from("<I", contents, position + 4)[0]
        chunk_start = position + 8
        chunk_end = chunk_start + chunk_size
        if chunk_end > len(contents):
            raise ValueError(f"{path} contains a truncated WAV chunk")
        chunk = contents[chunk_start:chunk_end]
        if chunk_id == b"fmt ":
            if len(chunk) < 16:
                raise ValueError(f"{path} contains a truncated fmt chunk")
            format_tag, channels, sample_rate = struct.unpack_from("<HHI", chunk, 0)
            bits = struct.unpack_from("<H", chunk, 14)[0]
        elif chunk_id == b"data":
            audio_bytes = chunk
        position = chunk_end + (chunk_size & 1)

    if (
        format_tag not in (3, 0xFFFE)
        or channels != 2
        or bits != 32
        or sample_rate is None
        or audio_bytes is None
    ):
        raise ValueError("expected a stereo 32-bit floating-point WAV")
    samples = np.frombuffer(audio_bytes, dtype="<f4")
    if len(samples) % 2 != 0:
        raise ValueError(f"{path} contains an incomplete interleaved frame")
    return sample_rate, samples.reshape(-1, 2)


def load_probe(path: Path, minimum_duration: float, label: str) -> Probe:
    sample_rate, audio = read_float_wav(path)
    duration = len(audio) / sample_rate
    if duration < minimum_duration:
        raise ValueError(
            f"{label} must be at least {minimum_duration:.2f}s for the canonical "
            f"event layout; {path} is {duration:.2f}s"
        )
    if not np.all(np.isfinite(audio)):
        raise ValueError(f"{path} contains a non-finite sample")
    return Probe(path, sample_rate, audio)


def interval(probe: Probe, start_seconds: float, end_seconds: float) -> np.ndarray:
    start = int(round(start_seconds * probe.sample_rate))
    end = int(round(end_seconds * probe.sample_rate))
    if start < 0 or end > len(probe.audio) or end <= start:
        raise ValueError(
            f"interval {start_seconds:.3f}s..{end_seconds:.3f}s falls outside "
            f"{probe.path}"
        )
    return np.asarray(probe.audio[start:end], dtype=np.float64)


def amplitude_db(value: float) -> float:
    return 20.0 * math.log10(max(float(value), SAMPLE_EPSILON))


def power_db(value: float) -> float:
    return 10.0 * math.log10(max(float(value), SAMPLE_EPSILON))


def correlation(first: np.ndarray, second: np.ndarray) -> float:
    left = np.asarray(first, dtype=np.float64).reshape(-1)
    right = np.asarray(second, dtype=np.float64).reshape(-1)
    if len(left) != len(right):
        raise ValueError("correlation vectors have unequal lengths")
    left = left - np.mean(left)
    right = right - np.mean(right)
    denominator = math.sqrt(float(np.dot(left, left)) * float(np.dot(right, right)))
    if denominator <= SAMPLE_EPSILON:
        raise ValueError("cannot correlate a silent or constant vector")
    return float(np.dot(left, right) / denominator)


def pairwise_correlations(vectors: Iterable[np.ndarray]) -> np.ndarray:
    vectors = list(vectors)
    values = [
        correlation(vectors[first], vectors[second])
        for first in range(len(vectors))
        for second in range(first + 1, len(vectors))
    ]
    return np.asarray(values, dtype=np.float64)


def power_spectrum(signal: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    centered = np.asarray(signal, dtype=np.float64) - np.mean(signal, axis=0)
    window = np.hanning(len(centered))[:, None]
    transform = np.fft.rfft(centered * window, axis=0)
    power = np.sum(np.abs(transform) ** 2, axis=1)
    frequencies = np.fft.rfftfreq(len(centered), 1.0 / sample_rate)
    return frequencies, power


def welch_power(
    signal: np.ndarray,
    sample_rate: int,
    requested_fft_size: int = 4096,
) -> tuple[np.ndarray, np.ndarray]:
    signal = np.asarray(signal, dtype=np.float64)
    fft_size = min(requested_fft_size, 1 << int(math.floor(math.log2(len(signal)))))
    hop = fft_size // 2
    window = np.hanning(fft_size)
    frames: list[np.ndarray] = []
    for start in range(0, len(signal) - fft_size + 1, hop):
        frame = signal[start : start + fft_size]
        frame = frame - np.mean(frame, axis=0)
        transform = np.fft.rfft(frame * window[:, None], axis=0)
        frames.append(np.sum(np.abs(transform) ** 2, axis=1))
    if not frames:
        raise ValueError("analysis window is too short for a Welch spectrum")
    frequencies = np.fft.rfftfreq(fft_size, 1.0 / sample_rate)
    return frequencies, np.mean(np.stack(frames), axis=0)


def quadratic_peak_frequency(
    frequencies: np.ndarray,
    power: np.ndarray,
    low_hz: float,
    high_hz: float,
) -> float:
    selected = (frequencies >= low_hz) & (frequencies <= high_hz)
    if not np.any(selected):
        raise ValueError("pitch-search band contains no FFT bin")
    peak = int(np.flatnonzero(selected)[np.argmax(power[selected])])
    if peak <= 0 or peak >= len(power) - 1:
        return float(frequencies[peak])
    values = np.log(np.maximum(power[peak - 1 : peak + 2], SAMPLE_EPSILON))
    denominator = values[0] - 2.0 * values[1] + values[2]
    offset = 0.0 if abs(denominator) < 1.0e-20 else 0.5 * (values[0] - values[2]) / denominator
    return float(frequencies[peak] + offset * (frequencies[1] - frequencies[0]))


def partial_frequency(fundamental: float, partial: int) -> float:
    stretch = math.sqrt(
        (1.0 + INHARMONICITY * partial * partial) / (1.0 + INHARMONICITY)
    )
    return fundamental * partial * stretch


def pitch_autocorrelation(signal: np.ndarray, sample_rate: int, fundamental: float) -> float:
    centered = np.asarray(signal, dtype=np.float64) - np.mean(signal, axis=0)
    minimum_lag = max(1, int(math.floor(sample_rate / (1.06 * fundamental))))
    maximum_lag = int(math.ceil(sample_rate / (0.94 * fundamental)))
    values: list[float] = []
    for lag in range(minimum_lag, maximum_lag + 1):
        leading = centered[:-lag]
        trailing = centered[lag:]
        denominator = math.sqrt(
            float(np.sum(leading * leading)) * float(np.sum(trailing * trailing))
        )
        if denominator > SAMPLE_EPSILON:
            values.append(float(np.sum(leading * trailing)) / denominator)
    return max(values) if values else 0.0


def attack_harmonic_mask(
    frequencies: np.ndarray,
    fundamental: float,
    maximum_frequency: float,
) -> np.ndarray:
    mask = np.zeros(len(frequencies), dtype=bool)
    partial = 1
    while True:
        center = partial_frequency(fundamental, partial)
        if center > maximum_frequency:
            break
        mask |= np.abs(frequencies - center) <= 35.0
        partial += 1
    return mask


def spectral_flatness_db(power: np.ndarray) -> float:
    power = np.asarray(power, dtype=np.float64)
    if len(power) == 0 or float(np.max(power)) <= SAMPLE_EPSILON:
        return -200.0
    floor = float(np.max(power)) * 1.0e-10
    geometric = math.exp(float(np.mean(np.log(np.maximum(power, floor)))))
    return power_db(geometric / float(np.mean(power)))


def smoothed_envelope(signal: np.ndarray, sample_rate: int) -> np.ndarray:
    instantaneous = np.sqrt(np.mean(np.asarray(signal) ** 2, axis=1))
    smoothing_samples = max(1, int(round(0.001 * sample_rate)))
    kernel = np.full(smoothing_samples, 1.0 / smoothing_samples)
    return np.convolve(instantaneous, kernel, mode="valid")


def log_spectrum_vector(signal: np.ndarray, sample_rate: int) -> np.ndarray:
    frequencies, power = power_spectrum(signal, sample_rate)
    selected = (frequencies >= 40.0) & (frequencies <= 12000.0)
    chosen = power[selected]
    floor = float(np.max(chosen)) * 1.0e-8
    return 10.0 * np.log10(np.maximum(chosen, floor))


def decay_fit(probe: Probe, start_age: float, end_age: float) -> DecayFit:
    signal = interval(probe, LONG_NOTE_ON + start_age, LONG_NOTE_ON + end_age)
    frame_samples = int(round(0.025 * probe.sample_rate))
    hop_samples = int(round(0.0125 * probe.sample_rate))
    times: list[float] = []
    levels: list[float] = []
    for start in range(0, len(signal) - frame_samples + 1, hop_samples):
        frame = signal[start : start + frame_samples]
        levels.append(amplitude_db(math.sqrt(float(np.mean(frame * frame)))))
        times.append(start_age + (start + 0.5 * frame_samples) / probe.sample_rate)
    time_values = np.asarray(times)
    level_values = np.asarray(levels)
    coefficients = np.polyfit(time_values, level_values, 1)
    predicted = np.polyval(coefficients, time_values)
    residual = level_values - predicted
    denominator = float(np.sum((level_values - np.mean(level_values)) ** 2))
    r_squared = 1.0 - float(np.sum(residual * residual)) / max(
        denominator, SAMPLE_EPSILON
    )
    return DecayFit(float(coefficients[0]), r_squared, float(np.std(residual)))


def harmonic_profile(probe: Probe, age: float) -> np.ndarray:
    half_window = 0.075
    signal = interval(
        probe,
        LONG_NOTE_ON + age - half_window,
        LONG_NOTE_ON + age + half_window,
    )
    frequencies, power = power_spectrum(signal, probe.sample_rate)
    fundamental = quadratic_peak_frequency(
        frequencies, power, MIDDLE_C_SEARCH[0], MIDDLE_C_SEARCH[1]
    )
    energies: list[float] = []
    for partial in range(1, 9):
        center = partial_frequency(fundamental, partial)
        core = np.abs(frequencies - center) <= 8.0
        side = (np.abs(frequencies - center) >= 12.0) & (
            np.abs(frequencies - center) <= 24.0
        )
        raw = float(np.sum(power[core]))
        local_floor = float(np.median(power[side])) if np.any(side) else 0.0
        energies.append(max(0.0, raw - local_floor * int(np.count_nonzero(core))))
    profile = np.asarray(energies)
    total = float(np.sum(profile))
    if total <= SAMPLE_EPSILON:
        raise ValueError("long-note harmonic profile is below the analysis floor")
    return profile / total


def log_spectral_shape(probe: Probe, age: float) -> np.ndarray:
    signal = interval(
        probe,
        LONG_NOTE_ON + age - 0.075,
        LONG_NOTE_ON + age + 0.075,
    )
    frequencies, power = power_spectrum(signal, probe.sample_rate)
    selected = (frequencies >= 80.0) & (frequencies <= 8000.0)
    chosen = power[selected]
    values = 10.0 * np.log10(np.maximum(chosen, float(np.max(chosen)) * 1.0e-9))
    return values - np.mean(values)


def stereo_metrics(signal: np.ndarray, sample_rate: int) -> StereoMetrics:
    left = signal[:, 0]
    right = signal[:, 1]
    mid = 0.5 * (left + right)
    side = 0.5 * (left - right)
    correlation_value = float(np.corrcoef(left, right)[0, 1])
    side_mid = amplitude_db(
        math.sqrt(float(np.mean(side * side)))
        / max(math.sqrt(float(np.mean(mid * mid))), SAMPLE_EPSILON)
    )
    ild = amplitude_db(
        math.sqrt(float(np.mean(left * left)))
        / max(math.sqrt(float(np.mean(right * right))), SAMPLE_EPSILON)
    )
    frame_samples = int(round(0.025 * sample_rate))
    hop_samples = frame_samples // 2
    frame_ild: list[float] = []
    for start in range(0, len(signal) - frame_samples + 1, hop_samples):
        frame = signal[start : start + frame_samples]
        left_rms = math.sqrt(float(np.mean(frame[:, 0] ** 2)))
        right_rms = math.sqrt(float(np.mean(frame[:, 1] ** 2)))
        frame_ild.append(amplitude_db(left_rms / max(right_rms, SAMPLE_EPSILON)))
    return StereoMetrics(correlation_value, side_mid, ild, float(np.std(frame_ild)))


def format_value(metric: Metric, value: float | None = None) -> str:
    value = metric.value if value is None else value
    if metric.unit == "%":
        return f"{100.0 * value:.{metric.precision}f}%"
    return f"{value:.{metric.precision}f}{metric.unit}"


def format_target(metric: Metric) -> str:
    target = metric.target
    if target is None:
        return "descriptive"
    if target.low is not None and target.high is not None:
        return f"{format_value(metric, target.low)}..{format_value(metric, target.high)}"
    if target.low is not None:
        return f">={format_value(metric, target.low)}"
    assert target.high is not None
    return f"<={format_value(metric, target.high)}"


def target_position(metric: Metric) -> str:
    target = metric.target
    if target is None or not math.isfinite(metric.value):
        return "--"
    if target.low is not None and metric.value < target.low:
        return "LOW"
    if target.high is not None and metric.value > target.high:
        return "HIGH"
    return "IN"


def print_metrics(title: str, metrics: list[Metric]) -> None:
    print(f"\n{title}")
    print("  position is descriptive against an unvalidated internal interval")
    for metric in metrics:
        print(
            f"  {metric.key:42s} {format_value(metric):>12s}  "
            f"target={format_target(metric):>18s}  position={target_position(metric):>4s}"
        )


def analyze_attack(probe: Probe) -> list[Metric]:
    window_specs = (
        ("0_15", 0.000, 0.015, Target(0.55, 0.80)),
        ("5_25", 0.005, 0.025, Target(0.70, 0.88)),
        ("15_40", 0.015, 0.040, Target(0.82, 0.95)),
        ("40_80", 0.040, 0.080, Target(0.90, 0.99)),
        ("80_150", 0.080, 0.150, Target(0.97, 1.00)),
    )
    metrics = [
        Metric(
            f"c4_pitch_autocorr_{label}ms",
            pitch_autocorrelation(
                interval(probe, LONG_NOTE_ON + start, LONG_NOTE_ON + end),
                probe.sample_rate,
                MIDDLE_C_HZ,
            ),
            "",
            4,
            target,
        )
        for label, start, end, target in window_specs
    ]

    attack = interval(probe, LONG_NOTE_ON, LONG_NOTE_ON + 0.040)
    frequencies, power = power_spectrum(attack, probe.sample_rate)
    audible = (frequencies >= 80.0) & (frequencies <= 8000.0)
    harmonic = attack_harmonic_mask(frequencies, MIDDLE_C_HZ, 8000.0)
    capture = float(np.sum(power[audible & harmonic])) / max(
        float(np.sum(power[audible])), SAMPLE_EPSILON
    )
    low_band = (frequencies >= 80.0) & (frequencies <= 2000.0)
    residual = low_band & ~harmonic
    residual_share = float(np.sum(power[residual])) / max(
        float(np.sum(power[low_band])), SAMPLE_EPSILON
    )
    metrics.extend(
        [
            Metric("c4_attack_harmonic_capture", capture, "%", 2, Target(0.80, 0.93)),
            Metric(
                "c4_attack_structured_residual_share",
                residual_share,
                "%",
                2,
                Target(0.08, 0.20),
            ),
            Metric(
                "c4_attack_residual_flatness_80_2k",
                spectral_flatness_db(power[residual]),
                "dB",
                2,
                Target(-18.0, -8.0),
            ),
        ]
    )

    repeated = [interval(probe, onset, onset + 0.100) for onset in REPEATED_ONSETS]
    waveform = pairwise_correlations(repeated)
    spectra = pairwise_correlations(
        log_spectrum_vector(attack_signal, probe.sample_rate)
        for attack_signal in repeated
    )
    peak_times = np.asarray(
        [
            1000.0
            * int(np.argmax(np.max(np.abs(attack_signal), axis=1)))
            / probe.sample_rate
            for attack_signal in repeated
        ]
    )
    metrics.extend(
        [
            Metric("equal_strike_waveform_corr", float(np.mean(waveform)), "", 5, Target(0.90, 0.97)),
            Metric("equal_strike_spectrum_corr", float(np.mean(spectra)), "", 5, Target(0.97, 0.995)),
            Metric("equal_strike_peak_time_spread", float(np.ptp(peak_times)), "ms", 3, Target(0.15, 0.80)),
        ]
    )
    return metrics


def line_cluster_metrics(
    frequencies: np.ndarray,
    power: np.ndarray,
    center: float,
    partial: int,
) -> list[Metric]:
    selected = (frequencies >= center - 8.0) & (frequencies <= center + 8.0)
    chosen_power = power[selected]
    if len(chosen_power) < 3 or float(np.max(chosen_power)) <= SAMPLE_EPSILON:
        count = 0
        second_level = -120.0
    else:
        local = (chosen_power[1:-1] > chosen_power[:-2]) & (
            chosen_power[1:-1] > chosen_power[2:]
        )
        local &= chosen_power[1:-1] > float(np.max(chosen_power)) * 1.0e-4
        peaks = chosen_power[1:-1][local]
        count = int(len(peaks))
        levels = sorted(
            [power_db(value / float(np.max(chosen_power))) for value in peaks],
            reverse=True,
        )
        second_level = levels[1] if len(levels) > 1 else -120.0
    return [
        Metric(f"late_h{partial}_resolved_peak_count", float(count), "", 0, Target(2.0, 4.0)),
        Metric(f"late_h{partial}_second_peak_level", second_level, "dB", 1, Target(-24.0, -6.0)),
    ]


def analyze_late(probe: Probe) -> list[Metric]:
    late = interval(probe, LONG_NOTE_ON + 1.0, LONG_NOTE_ON + 3.0)
    full_frequencies, full_power = power_spectrum(late, probe.sample_rate)
    fundamental = quadratic_peak_frequency(
        full_frequencies, full_power, MIDDLE_C_SEARCH[0], MIDDLE_C_SEARCH[1]
    )

    frequencies, power = welch_power(late, probe.sample_rate)
    audible = (frequencies >= 40.0) & (frequencies <= 12000.0)
    harmonic = np.zeros(len(frequencies), dtype=bool)
    partial = 1
    while True:
        center = partial_frequency(fundamental, partial)
        if center > 12000.0:
            break
        harmonic |= np.abs(frequencies - center) <= max(18.0, 0.009 * center)
        partial += 1
    concentration = float(np.sum(power[audible & harmonic])) / max(
        float(np.sum(power[audible])), SAMPLE_EPSILON
    )

    profiles = [harmonic_profile(probe, age) for age in np.arange(0.10, 2.0001, 0.05)]
    profile_tv = np.asarray(
        [
            0.5 * float(np.sum(np.abs(profiles[index] - profiles[index - 1])))
            for index in range(1, len(profiles))
        ]
    )
    spectral_shapes = [
        log_spectral_shape(probe, age) for age in np.arange(0.10, 2.0001, 0.05)
    ]
    adjacent_spectral_corr = np.asarray(
        [
            correlation(spectral_shapes[index - 1], spectral_shapes[index])
            for index in range(1, len(spectral_shapes))
        ]
    )
    late_fit = decay_fit(probe, 1.0, 3.0)
    two_second_profile = harmonic_profile(probe, 2.0)
    positive = two_second_profile[two_second_profile > 0.0]
    entropy = -float(np.sum(positive * np.log(positive)))

    metrics = [
        Metric("late_harmonic_concentration", concentration, "%", 2, Target(0.92, 0.98)),
        Metric("late_spectral_flatness", spectral_flatness_db(power[audible]), "dB", 2, Target(-58.0, -40.0)),
        Metric("profile_tv_50ms_median", float(np.median(profile_tv)), "", 4, Target(0.012, 0.040)),
        Metric("profile_tv_50ms_p95", float(np.percentile(profile_tv, 95.0)), "", 4, Target(0.05, 0.15)),
        Metric("profile_tv_0_1_2s_cumulative", float(np.sum(profile_tv)), "", 3, Target(0.8, 2.0)),
        Metric("adjacent_150ms_log_spectrum_corr", float(np.median(adjacent_spectral_corr)), "", 5, Target(0.985, 0.997)),
        Metric("late_decay_r_squared", late_fit.r_squared, "", 5, Target(0.95, 0.99)),
        Metric("late_decay_residual_motion", late_fit.residual_std_db, "dB", 3, Target(0.8, 2.0)),
        Metric("effective_partial_count_2s", math.exp(entropy), "", 3, Target(1.4, 2.5)),
    ]
    for partial in range(1, 4):
        metrics.extend(
            line_cluster_metrics(
                full_frequencies,
                full_power,
                partial_frequency(fundamental, partial),
                partial,
            )
        )
    return metrics


def residual_body_shape(probe: Probe, note: int, onset: float) -> np.ndarray:
    signal = interval(probe, onset + 0.100, onset + 0.800)
    frequencies, power = power_spectrum(signal, probe.sample_rate)
    fundamental = 440.0 * 2.0 ** ((note - 69) / 12.0)
    residual = np.ones(len(frequencies), dtype=bool)
    partial = 1
    while True:
        center = partial_frequency(fundamental, partial)
        if center > 8000.0:
            break
        residual &= np.abs(frequencies - center) > max(18.0, 0.009 * center)
        partial += 1

    log_frequency = np.log2(np.maximum(frequencies[1:], 1.0e-9))
    residual = residual[1:]
    power = power[1:]
    grid = np.geomspace(80.0, 8000.0, 240)
    values: list[float] = []
    for center in grid:
        distance = (log_frequency - math.log2(center)) / (1.0 / 12.0)
        weights = np.exp(-0.5 * distance * distance) * residual
        values.append(float(np.sum(weights * power)) / max(float(np.sum(weights)), SAMPLE_EPSILON))
    result = np.asarray(values)
    result = 10.0 * np.log10(np.maximum(result, float(np.max(result)) * 1.0e-10))
    return result - np.mean(result)


def analyze_range(
    organic_probe: Probe,
    range_probe: Probe,
) -> tuple[list[Metric], list[tuple[int, StereoMetrics]]]:
    note_stereo: list[tuple[int, StereoMetrics]] = []
    for note, onset in RANGE_EVENTS:
        body = interval(range_probe, onset + 0.100, onset + 0.800)
        note_stereo.append((note, stereo_metrics(body, range_probe.sample_rate)))

    c7_onset = RANGE_EVENTS[-1][1]
    c7 = interval(range_probe, c7_onset, c7_onset + 0.100)
    first_ten = int(round(0.010 * range_probe.sample_rate))
    first_ten_share = float(np.sum(c7[:first_ten] ** 2)) / max(
        float(np.sum(c7 * c7)), SAMPLE_EPSILON
    )
    peak = float(np.max(np.abs(c7)))
    rms = math.sqrt(float(np.mean(c7 * c7)))
    short_c7 = interval(range_probe, c7_onset, c7_onset + 0.040)
    frequencies, power = power_spectrum(short_c7, range_probe.sample_rate)
    audible = (frequencies >= 80.0) & (frequencies <= 8000.0)
    centroid = float(np.sum(frequencies[audible] * power[audible])) / max(
        float(np.sum(power[audible])), SAMPLE_EPSILON
    )
    c7_frequency = 440.0 * 2.0 ** ((96 - 69) / 12.0)

    correlations = np.asarray([metrics.correlation for _, metrics in note_stereo])
    side_mid = np.asarray([metrics.side_mid_db for _, metrics in note_stereo])
    ild = np.asarray([metrics.ild_db for _, metrics in note_stereo])
    body_shapes = [
        residual_body_shape(range_probe, note, onset) for note, onset in RANGE_EVENTS
    ]
    body_correlations = pairwise_correlations(body_shapes)

    long_late = stereo_metrics(
        interval(organic_probe, LONG_NOTE_ON + 1.0, LONG_NOTE_ON + 3.0),
        organic_probe.sample_rate,
    )
    metrics = [
        Metric("c7_first_10ms_energy", first_ten_share, "%", 2, Target(0.30, 0.45)),
        Metric("c7_attack_crest", amplitude_db(peak / max(rms, SAMPLE_EPSILON)), "dB", 2, Target(12.0, 16.0)),
        Metric("c7_attack_centroid_over_f0", centroid / c7_frequency, "x", 2, Target(1.3, 2.5)),
        Metric("body_residual_corr_mean", float(np.mean(body_correlations)), "", 4, Target(0.45, 0.75)),
        Metric("body_residual_corr_max", float(np.max(body_correlations)), "", 4, Target(None, 0.90)),
        Metric("stereo_max_adjacent_corr_step", float(np.max(np.abs(np.diff(correlations)))), "", 3, Target(None, 0.25)),
        Metric("stereo_max_adjacent_side_mid_step", float(np.max(np.abs(np.diff(side_mid)))), "dB", 2, Target(None, 4.0)),
        Metric("stereo_max_adjacent_ild_step", float(np.max(np.abs(np.diff(ild)))), "dB", 2, Target(None, 3.0)),
        Metric("stereo_c7_lr_corr", note_stereo[-1][1].correlation, "", 3, Target(0.30, 0.95)),
        Metric("stereo_c7_side_mid", note_stereo[-1][1].side_mid_db, "dB", 2, Target(-18.0, -6.0)),
        Metric("long_c4_late_lr_corr", long_late.correlation, "", 3, Target(0.75, 0.95)),
        Metric("long_c4_late_ild_motion", long_late.ild_motion_db, "dB", 2, Target(0.5, 2.0)),
    ]
    return metrics, note_stereo


def print_stereo_table(note_stereo: list[tuple[int, StereoMetrics]]) -> None:
    print("\nRegister body stereo, 100-800ms")
    print("  MIDI     L/R corr    side/mid dB      ILD dB    ILD motion dB")
    for note, metrics in note_stereo:
        print(
            f"  {note:4d}    {metrics.correlation:9.3f}    "
            f"{metrics.side_mid_db:11.2f}    {metrics.ild_db:8.2f}    "
            f"{metrics.ild_motion_db:13.2f}"
        )


def main() -> None:
    parser = argparse.ArgumentParser(
        description=(
            "Report provisional v0.6 attack, tail-density, C7, body, and stereo "
            "diagnostics. Results are informational and never gate a build."
        )
    )
    parser.add_argument("organic_probe", type=Path, help="canonical --organic-probe WAV")
    parser.add_argument("range_probe", type=Path, help="canonical --range-probe WAV")
    args = parser.parse_args()

    try:
        organic = load_probe(args.organic_probe, LONG_NOTE_ON + 3.0, "organic probe")
        range_probe = load_probe(
            args.range_probe, RANGE_EVENTS[-1][1] + 0.8, "range probe"
        )
        attack_metrics = analyze_attack(organic)
        late_metrics = analyze_late(organic)
        range_metrics, note_stereo = analyze_range(organic, range_probe)
    except (OSError, ValueError) as error:
        parser.error(str(error))
        return

    print("Additive Piano v0.6 waveguide-readiness report")
    print(
        f"Organic: {organic.path}  sampleRate={organic.sample_rate} "
        f"duration={len(organic.audio) / organic.sample_rate:.3f}s"
    )
    print(
        f"Range:   {range_probe.path}  sampleRate={range_probe.sample_rate} "
        f"duration={len(range_probe.audio) / range_probe.sample_rate:.3f}s"
    )
    print("Targets are provisional internal hypotheses; LOW/HIGH are not failures.")

    print_metrics("Early C4 periodic lock and strike structure", attack_metrics)
    print_metrics("Late line density and profile motion", late_metrics)
    print_stereo_table(note_stereo)
    print_metrics("C7, body stationarity, and stereo continuity", range_metrics)
    print("\nRESULT INFORMATIONAL: no perceptual quality gates are configured.")


if __name__ == "__main__":
    main()
