#!/usr/bin/env python3
"""Report measurable "digitality" fingerprints in Additive Piano probes.

The expected inputs are the deterministic renders emitted by::

    AdditivePianoRender output.wav --organic-probe
    AdditivePianoRender output.wav --range-probe

The measurements are tuning diagnostics, not claims about universal acoustic-
piano limits.  No quality gates are configured yet.  Baseline files can be
supplied to print current-minus-baseline deltas while the voicing evolves.

This standalone developer utility deliberately depends only on NumPy.
"""

from __future__ import annotations

import argparse
import math
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

import numpy as np


REPEATED_STRIKE_ONSETS = tuple(0.50 + 1.05 * index for index in range(8))
LONG_NOTE_ON = 9.50
RANGE_NOTES = (
    (36, 0.50),
    (48, 2.15),
    (60, 3.80),
    (72, 5.45),
    (84, 7.10),
    (96, 8.75),
)
MIDDLE_C_SEARCH_HZ = (245.0, 278.0)
MIDDLE_C_INHARMONICITY = 0.000065
NOMINAL_MIDDLE_C_HZ = 261.625565
PROFILE_PARTIAL_COUNT = 8
PROFILE_WINDOW_SECONDS = 0.150
PROFILE_HOP_SECONDS = 0.050
PROFILE_START_AGE = 0.100
PROFILE_END_AGE = 2.000
DENSITY_CHECKPOINTS = (0.5, 1.0, 2.0)
HARMONIC_CORE_HALF_WIDTH_HZ = 8.0
HARMONIC_SIDE_INNER_HZ = 12.0
HARMONIC_SIDE_OUTER_HZ = 24.0
EPSILON = 1.0e-30


@dataclass(frozen=True)
class Metric:
    key: str
    value: float
    unit: str = ""
    precision: int = 3


@dataclass(frozen=True)
class DecayFit:
    slope_db_per_second: float
    linearity_r_squared: float
    residual_motion_db: float


@dataclass(frozen=True)
class ProbeAudio:
    path: Path
    sample_rate: int
    audio: np.ndarray


@dataclass(frozen=True)
class LateTextureCheckpoint:
    age: float
    effective_bins: float
    local_off_harmonic_share: float
    harmonic_profile: np.ndarray
    profile_entropy: float
    profile_centroid: float


def read_float_wav(path: Path) -> tuple[int, np.ndarray]:
    contents = path.read_bytes()
    if contents[:4] != b"RIFF" or contents[8:12] != b"WAVE":
        raise ValueError(f"{path} is not a RIFF/WAVE file")

    position = 12
    channels = sample_rate = bits = format_tag = None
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
        channels != 2
        or bits != 32
        or format_tag not in (3, 0xFFFE)
        or audio_bytes is None
        or sample_rate is None
    ):
        raise ValueError("expected a stereo 32-bit floating-point WAV")

    samples = np.frombuffer(audio_bytes, dtype="<f4")
    if len(samples) % channels != 0:
        raise ValueError(f"{path} contains an incomplete interleaved audio frame")
    return sample_rate, samples.reshape(-1, channels)


def load_probe(path: Path, minimum_duration: float, description: str) -> ProbeAudio:
    sample_rate, audio = read_float_wav(path)
    duration = len(audio) / sample_rate
    if duration < minimum_duration:
        raise ValueError(
            f"{description} must be at least {minimum_duration:.2f}s for the canonical "
            f"layout; {path} is {duration:.2f}s"
        )
    if not np.all(np.isfinite(audio)):
        raise ValueError(f"{path} contains a non-finite audio sample")
    return ProbeAudio(path, sample_rate, audio)


def extract_interval(
    probe: ProbeAudio,
    start_seconds: float,
    end_seconds: float,
) -> np.ndarray:
    start = int(round(start_seconds * probe.sample_rate))
    end = int(round(end_seconds * probe.sample_rate))
    if start < 0 or end > len(probe.audio) or end <= start:
        raise ValueError(
            f"analysis interval {start_seconds:.3f}s..{end_seconds:.3f}s falls "
            f"outside {probe.path}"
        )
    return np.asarray(probe.audio[start:end], dtype=np.float64)


def extract_centered(
    probe: ProbeAudio,
    center_seconds: float,
    duration_seconds: float,
) -> np.ndarray:
    return extract_interval(
        probe,
        center_seconds - 0.5 * duration_seconds,
        center_seconds + 0.5 * duration_seconds,
    )


def amplitude_db(value: float) -> float:
    return 20.0 * math.log10(max(float(value), EPSILON))


def power_db(value: float) -> float:
    return 10.0 * math.log10(max(float(value), EPSILON))


def correlation(first: np.ndarray, second: np.ndarray) -> float:
    left = np.asarray(first, dtype=np.float64).reshape(-1)
    right = np.asarray(second, dtype=np.float64).reshape(-1)
    if len(left) != len(right):
        raise ValueError("correlation vectors must have equal lengths")
    left = left - np.mean(left)
    right = right - np.mean(right)
    denominator = math.sqrt(float(np.dot(left, left)) * float(np.dot(right, right)))
    if denominator <= EPSILON:
        raise ValueError("cannot correlate a silent or constant analysis vector")
    return float(np.dot(left, right) / denominator)


def pairwise_values(vectors: Iterable[np.ndarray]) -> np.ndarray:
    vectors = list(vectors)
    values = [
        correlation(vectors[first], vectors[second])
        for first in range(len(vectors))
        for second in range(first + 1, len(vectors))
    ]
    if not values:
        raise ValueError("at least two vectors are required for pairwise analysis")
    return np.asarray(values, dtype=np.float64)


def smoothed_envelope(signal: np.ndarray, sample_rate: int) -> np.ndarray:
    instantaneous = np.sqrt(np.mean(np.asarray(signal, dtype=np.float64) ** 2, axis=1))
    smoothing_samples = max(1, int(round(0.001 * sample_rate)))
    kernel = np.full(smoothing_samples, 1.0 / smoothing_samples)
    return np.convolve(instantaneous, kernel, mode="valid")


def power_spectrum(signal: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    centered = np.asarray(signal, dtype=np.float64) - np.mean(signal, axis=0)
    window = np.hanning(len(centered))[:, None]
    transform = np.fft.rfft(centered * window, axis=0)
    power = np.sum(np.abs(transform) ** 2, axis=1)
    frequencies = np.fft.rfftfreq(len(centered), 1.0 / sample_rate)
    return frequencies, power


def log_spectrum_vector(signal: np.ndarray, sample_rate: int) -> np.ndarray:
    frequencies, power = power_spectrum(signal, sample_rate)
    selected = (frequencies >= 40.0) & (frequencies <= 12000.0)
    selected_power = power[selected]
    if len(selected_power) == 0 or float(np.max(selected_power)) <= EPSILON:
        raise ValueError("attack spectrum is below the analysis floor")
    floor = float(np.max(selected_power)) * 1.0e-8
    return 10.0 * np.log10(np.maximum(selected_power, floor))


def welch_power(
    signal: np.ndarray,
    sample_rate: int,
    requested_fft_size: int = 4096,
) -> tuple[np.ndarray, np.ndarray]:
    signal = np.asarray(signal, dtype=np.float64)
    if len(signal) < 32:
        raise ValueError("spectral window is too short")

    maximum_power = int(math.floor(math.log2(len(signal))))
    fft_size = min(requested_fft_size, 1 << maximum_power)
    hop = max(1, fft_size // 2)
    window = np.hanning(fft_size)
    accumulated: list[np.ndarray] = []
    for start in range(0, len(signal) - fft_size + 1, hop):
        frame = signal[start : start + fft_size]
        frame = frame - np.mean(frame, axis=0)
        transform = np.fft.rfft(frame * window[:, None], axis=0)
        accumulated.append(np.sum(np.abs(transform) ** 2, axis=1))
    if not accumulated:
        raise ValueError("spectral window does not contain a complete FFT frame")
    frequencies = np.fft.rfftfreq(fft_size, 1.0 / sample_rate)
    return frequencies, np.mean(np.stack(accumulated), axis=0)


def decay_fit(
    probe: ProbeAudio,
    note_on: float,
    start_age: float,
    end_age: float,
) -> DecayFit:
    signal = extract_interval(probe, note_on + start_age, note_on + end_age)
    frame_samples = int(round(0.025 * probe.sample_rate))
    hop_samples = int(round(0.0125 * probe.sample_rate))
    times: list[float] = []
    levels: list[float] = []
    for start in range(0, len(signal) - frame_samples + 1, hop_samples):
        frame = signal[start : start + frame_samples]
        rms = math.sqrt(float(np.mean(frame * frame)))
        times.append(start_age + (start + 0.5 * frame_samples) / probe.sample_rate)
        levels.append(amplitude_db(rms))

    if len(levels) < 3:
        raise ValueError("decay interval is too short for a linear fit")
    time_values = np.asarray(times)
    level_values = np.asarray(levels)
    coefficients = np.polyfit(time_values, level_values, 1)
    predicted = np.polyval(coefficients, time_values)
    residual = level_values - predicted
    denominator = float(np.sum((level_values - np.mean(level_values)) ** 2))
    r_squared = 1.0 - float(np.sum(residual * residual)) / max(denominator, EPSILON)
    return DecayFit(
        slope_db_per_second=float(coefficients[0]),
        linearity_r_squared=r_squared,
        residual_motion_db=float(np.std(residual)),
    )


def detect_middle_c(signal: np.ndarray, sample_rate: int) -> float:
    frequencies, power = power_spectrum(signal, sample_rate)
    selected = (
        (frequencies >= MIDDLE_C_SEARCH_HZ[0])
        & (frequencies <= MIDDLE_C_SEARCH_HZ[1])
    )
    if not np.any(selected) or float(np.sum(power[selected])) <= EPSILON:
        raise ValueError("could not detect the held C4 fundamental")
    return float(frequencies[selected][np.argmax(power[selected])])


def partial_frequency(fundamental: float, partial: int) -> float:
    numerator = 1.0 + MIDDLE_C_INHARMONICITY * partial * partial
    denominator = 1.0 + MIDDLE_C_INHARMONICITY
    return fundamental * partial * math.sqrt(numerator / denominator)


def late_texture_checkpoint(
    probe: ProbeAudio,
    fundamental: float,
    age: float,
) -> LateTextureCheckpoint:
    """Describe late line density and the narrow shoulders around H1..H8.

    Three overlapping snapshots are reduced by their median, preventing a
    single beat crest from dominating the result. ``effective_bins`` is inverse
    spectral concentration: one perfectly isolated FFT line approaches one.
    The values are tuning diagnostics, not acoustic-piano quality gates.
    """
    if age < PROFILE_START_AGE or age > PROFILE_END_AGE:
        raise ValueError(f"late-texture checkpoint {age:.3f}s is outside its profile range")

    effective_bins: list[float] = []
    off_harmonic_shares: list[float] = []
    profiles: list[np.ndarray] = []
    for offset in (-PROFILE_HOP_SECONDS, 0.0, PROFILE_HOP_SECONDS):
        signal = extract_centered(
            probe,
            LONG_NOTE_ON + age + offset,
            PROFILE_WINDOW_SECONDS,
        )
        frequencies, power = power_spectrum(signal, probe.sample_rate)
        audible = (frequencies >= 40.0) & (frequencies <= 12000.0)
        audible_power = power[audible]
        total = float(np.sum(audible_power))
        if total <= EPSILON:
            raise ValueError(f"late C4 texture at {age:.3f}s is below the analysis floor")
        effective_bins.append(
            total * total / max(float(np.sum(audible_power**2)), EPSILON)
        )

        core_energies: list[float] = []
        local_core = 0.0
        local_side = 0.0
        for partial in range(1, PROFILE_PARTIAL_COUNT + 1):
            center = partial_frequency(fundamental, partial)
            distance = np.abs(frequencies - center)
            core = distance <= HARMONIC_CORE_HALF_WIDTH_HZ
            side = (
                (distance >= HARMONIC_SIDE_INNER_HZ)
                & (distance <= HARMONIC_SIDE_OUTER_HZ)
            )
            core_energy = float(np.sum(power[core]))
            side_energy = float(np.sum(power[side]))
            core_energies.append(core_energy)
            local_core += core_energy
            local_side += side_energy

        local_total = local_core + local_side
        profile_total = sum(core_energies)
        if local_total <= EPSILON or profile_total <= EPSILON:
            raise ValueError(f"late C4 harmonic profile at {age:.3f}s is below the floor")
        off_harmonic_shares.append(local_side / local_total)
        profiles.append(np.asarray(core_energies, dtype=np.float64) / profile_total)

    representative = np.median(np.stack(profiles), axis=0)
    representative /= max(float(np.sum(representative)), EPSILON)
    positive = representative[representative > 0.0]
    entropy = -float(np.sum(positive * np.log(positive))) / math.log(PROFILE_PARTIAL_COUNT)
    partial_numbers = np.arange(1, PROFILE_PARTIAL_COUNT + 1, dtype=np.float64)
    return LateTextureCheckpoint(
        age=age,
        effective_bins=float(np.median(effective_bins)),
        local_off_harmonic_share=float(np.median(off_harmonic_shares)),
        harmonic_profile=representative,
        profile_entropy=entropy,
        profile_centroid=float(np.sum(partial_numbers * representative)),
    )


def late_texture_metrics(probe: ProbeAudio, fundamental: float) -> list[Metric]:
    checkpoints = [
        late_texture_checkpoint(probe, fundamental, age)
        for age in DENSITY_CHECKPOINTS
    ]
    metrics: list[Metric] = []
    for checkpoint in checkpoints:
        age_ms = int(round(1000.0 * checkpoint.age))
        metrics.extend(
            [
                Metric(
                    f"late_density_{age_ms}ms_effective_bins",
                    checkpoint.effective_bins,
                    " bins",
                    2,
                ),
                Metric(
                    f"late_off_harmonic_{age_ms}ms_local_share",
                    checkpoint.local_off_harmonic_share,
                    "%",
                    2,
                ),
                Metric(
                    f"late_profile_{age_ms}ms_entropy",
                    checkpoint.profile_entropy,
                    "",
                    4,
                ),
                Metric(
                    f"late_profile_{age_ms}ms_centroid",
                    checkpoint.profile_centroid,
                    " partial",
                    3,
                ),
            ]
        )

    for first, second in zip(checkpoints, checkpoints[1:]):
        first_ms = int(round(1000.0 * first.age))
        second_ms = int(round(1000.0 * second.age))
        total_variation = 0.5 * float(
            np.sum(np.abs(first.harmonic_profile - second.harmonic_profile))
        )
        metrics.append(
            Metric(
                f"late_profile_{first_ms}ms_to_{second_ms}ms_motion",
                total_variation,
                "%",
                2,
            )
        )
    return metrics


def late_spectral_metrics(probe: ProbeAudio) -> list[Metric]:
    late = extract_interval(probe, LONG_NOTE_ON + 1.0, LONG_NOTE_ON + 3.0)
    fundamental = detect_middle_c(late, probe.sample_rate)
    frequencies, power = welch_power(late, probe.sample_rate)
    audible = (frequencies >= 40.0) & (frequencies <= 12000.0)
    audible_power = power[audible]
    total = float(np.sum(audible_power))
    if total <= EPSILON:
        raise ValueError("late C4 spectrum is below the analysis floor")

    harmonic_mask = np.zeros(len(frequencies), dtype=bool)
    partial = 1
    while True:
        center = partial_frequency(fundamental, partial)
        if center > 12000.0:
            break
        half_width = max(18.0, 0.009 * center)
        harmonic_mask |= np.abs(frequencies - center) <= half_width
        partial += 1
    concentration = float(np.sum(power[harmonic_mask & audible])) / total

    floor = float(np.max(audible_power)) * 1.0e-10
    geometric_mean = math.exp(float(np.mean(np.log(np.maximum(audible_power, floor)))))
    flatness_db = power_db(geometric_mean / float(np.mean(audible_power)))

    first = extract_interval(probe, LONG_NOTE_ON + 1.0, LONG_NOTE_ON + 2.0)
    second = extract_interval(probe, LONG_NOTE_ON + 2.0, LONG_NOTE_ON + 3.0)
    first_frequencies, first_power = welch_power(first, probe.sample_rate)
    second_frequencies, second_power = welch_power(second, probe.sample_rate)
    if not np.array_equal(first_frequencies, second_frequencies):
        raise ValueError("late spectral-evolution windows use incompatible FFT grids")
    selected = (first_frequencies >= 40.0) & (first_frequencies <= 12000.0)
    first_selected = first_power[selected]
    second_selected = second_power[selected]
    first_log = 10.0 * np.log10(
        np.maximum(first_selected, float(np.max(first_selected)) * 1.0e-9)
    )
    second_log = 10.0 * np.log10(
        np.maximum(second_selected, float(np.max(second_selected)) * 1.0e-9)
    )
    evolution_correlation = correlation(first_log, second_log)
    first_shape = first_log - np.mean(first_log)
    second_shape = second_log - np.mean(second_log)
    evolution_rms_db = math.sqrt(float(np.mean((second_shape - first_shape) ** 2)))

    metrics = [
        Metric("late_detected_f0", fundamental, "Hz", 2),
        Metric("late_harmonic_concentration", concentration, "%", 2),
        Metric("late_spectral_flatness", flatness_db, "dB", 2),
        Metric("late_spectrum_1_2_vs_2_3_corr", evolution_correlation, "", 5),
        Metric("late_spectrum_shape_change", evolution_rms_db, "dB", 2),
    ]
    metrics.extend(late_texture_metrics(probe, fundamental))
    return metrics


def analyze_organic(path: Path) -> tuple[ProbeAudio, list[Metric]]:
    probe = load_probe(path, LONG_NOTE_ON + 3.0, "organic probe")
    attacks = [
        extract_interval(probe, onset, onset + 0.100)
        for onset in REPEATED_STRIKE_ONSETS
    ]
    waveform_correlations = pairwise_values(attacks)
    envelope_correlations = pairwise_values(
        smoothed_envelope(attack, probe.sample_rate) for attack in attacks
    )
    spectral_correlations = pairwise_values(
        log_spectrum_vector(attack, probe.sample_rate) for attack in attacks
    )
    peak_times_ms = np.asarray(
        [
            1000.0
            * int(np.argmax(np.max(np.abs(attack), axis=1)))
            / probe.sample_rate
            for attack in attacks
        ]
    )

    early = decay_fit(probe, LONG_NOTE_ON, 0.100, 0.800)
    late = decay_fit(probe, LONG_NOTE_ON, 1.000, 3.000)
    metrics = [
        Metric("strike_waveform_corr_mean", float(np.mean(waveform_correlations)), "", 5),
        Metric("strike_waveform_corr_min", float(np.min(waveform_correlations)), "", 5),
        Metric("strike_envelope_corr_mean", float(np.mean(envelope_correlations)), "", 5),
        Metric("strike_envelope_corr_min", float(np.min(envelope_correlations)), "", 5),
        Metric("strike_spectrum_corr_mean", float(np.mean(spectral_correlations)), "", 5),
        Metric("strike_spectrum_corr_min", float(np.min(spectral_correlations)), "", 5),
        Metric("strike_peak_time_spread", float(np.ptp(peak_times_ms)), "ms", 3),
        Metric("strike_peak_time_std", float(np.std(peak_times_ms)), "ms", 3),
        Metric("long_decay_100_800_slope", early.slope_db_per_second, "dB/s", 2),
        Metric("long_decay_100_800_r_squared", early.linearity_r_squared, "", 5),
        Metric("long_decay_100_800_residual", early.residual_motion_db, "dB", 3),
        Metric("long_decay_1_3_slope", late.slope_db_per_second, "dB/s", 2),
        Metric("long_decay_1_3_r_squared", late.linearity_r_squared, "", 5),
        Metric("long_decay_1_3_residual", late.residual_motion_db, "dB", 3),
    ]
    metrics.extend(late_spectral_metrics(probe))
    return probe, metrics


def analyze_range(
    path: Path,
) -> tuple[ProbeAudio, list[Metric], dict[int, DecayFit]]:
    required_duration = RANGE_NOTES[-1][1] + 0.800
    probe = load_probe(path, required_duration, "range probe")
    attacks = [
        extract_interval(probe, onset, onset + 0.100)
        for _, onset in RANGE_NOTES
    ]
    onset_envelopes = [
        smoothed_envelope(attack, probe.sample_rate) for attack in attacks
    ]
    all_register_correlations = pairwise_values(onset_envelopes)
    adjacent_correlations = np.asarray(
        [
            correlation(onset_envelopes[index], onset_envelopes[index + 1])
            for index in range(len(onset_envelopes) - 1)
        ]
    )

    c7 = attacks[-1]
    ten_milliseconds = int(round(0.010 * probe.sample_rate))
    early_energy = float(np.sum(c7[:ten_milliseconds] ** 2))
    attack_energy = float(np.sum(c7 ** 2))
    first_ten_fraction = early_energy / max(attack_energy, EPSILON)
    c7_rms = math.sqrt(float(np.mean(c7 * c7)))
    c7_peak = float(np.max(np.abs(c7)))
    c7_peak_time_ms = (
        1000.0
        * int(np.argmax(np.max(np.abs(c7), axis=1)))
        / probe.sample_rate
    )

    decays = {
        note: decay_fit(probe, onset, 0.100, 0.800)
        for note, onset in RANGE_NOTES
    }
    decay_r_squared = np.asarray(
        [fit.linearity_r_squared for fit in decays.values()]
    )
    decay_residuals = np.asarray(
        [fit.residual_motion_db for fit in decays.values()]
    )
    metrics = [
        Metric(
            "range_onset_envelope_corr_mean",
            float(np.mean(all_register_correlations)),
            "",
            5,
        ),
        Metric(
            "range_onset_envelope_corr_min",
            float(np.min(all_register_correlations)),
            "",
            5,
        ),
        Metric(
            "range_onset_envelope_corr_adjacent_mean",
            float(np.mean(adjacent_correlations)),
            "",
            5,
        ),
        Metric(
            "range_decay_100_800_r_squared_median",
            float(np.median(decay_r_squared)),
            "",
            5,
        ),
        Metric(
            "range_decay_100_800_r_squared_max",
            float(np.max(decay_r_squared)),
            "",
            5,
        ),
        Metric(
            "range_decay_100_800_residual_median",
            float(np.median(decay_residuals)),
            "dB",
            3,
        ),
        Metric("c7_first_10ms_energy", first_ten_fraction, "%", 2),
        Metric("c7_first_10ms_energy_relative", power_db(first_ten_fraction), "dB", 2),
        Metric("c7_attack_crest", amplitude_db(c7_peak / max(c7_rms, EPSILON)), "dB", 2),
        Metric("c7_attack_peak_time", c7_peak_time_ms, "ms", 3),
    ]
    return probe, metrics, decays


def metric_map(metrics: Iterable[Metric] | None) -> dict[str, Metric]:
    if metrics is None:
        return {}
    return {metric.key: metric for metric in metrics}


def format_value(metric: Metric, value: float | None = None) -> str:
    value = metric.value if value is None else value
    if metric.unit == "%":
        return f"{100.0 * value:.{metric.precision}f}%"
    suffix = metric.unit
    return f"{value:.{metric.precision}f}{suffix}"


def format_delta(metric: Metric, baseline_value: float) -> str:
    delta = metric.value - baseline_value
    if metric.unit == "%":
        return f"{100.0 * delta:+.{metric.precision}f}pp"
    return f"{delta:+.{metric.precision}f}{metric.unit}"


def print_metrics(
    title: str,
    metrics: list[Metric],
    baseline_metrics: list[Metric] | None,
) -> None:
    baseline_by_key = metric_map(baseline_metrics)
    print(f"\n{title}")
    for metric in metrics:
        current = format_value(metric)
        baseline = baseline_by_key.get(metric.key)
        if baseline is None:
            print(f"  {metric.key:43s} {current:>13s}")
        else:
            print(
                f"  {metric.key:43s} {current:>13s}  "
                f"baseline={format_value(baseline):>13s}  "
                f"delta={format_delta(metric, baseline.value):>12s}"
            )


def print_range_decay_table(
    decays: dict[int, DecayFit],
    baseline_decays: dict[int, DecayFit] | None,
) -> None:
    print("\nRange 100-800ms decay by note")
    if baseline_decays is None:
        print("  MIDI    slope dB/s        R^2    residual dB")
    else:
        print("  MIDI    slope dB/s        R^2    residual dB      deltas slope/R^2/residual")
    for note, fit in decays.items():
        line = (
            f"  {note:4d}  {fit.slope_db_per_second:12.2f}  "
            f"{fit.linearity_r_squared:9.5f}  {fit.residual_motion_db:13.3f}"
        )
        if baseline_decays is not None and note in baseline_decays:
            baseline = baseline_decays[note]
            line += (
                f"    {fit.slope_db_per_second - baseline.slope_db_per_second:+.2f}/"
                f"{fit.linearity_r_squared - baseline.linearity_r_squared:+.5f}/"
                f"{fit.residual_motion_db - baseline.residual_motion_db:+.3f}"
            )
        print(line)


def print_probe_header(label: str, probe: ProbeAudio) -> None:
    print(
        f"{label}: {probe.path}\n"
        f"  sampleRate={probe.sample_rate} channels={probe.audio.shape[1]} "
        f"duration={len(probe.audio) / probe.sample_rate:.3f}s"
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description=(
            "Report repeatability, decay, late-spectrum, range-envelope, and "
            "C7-onset diagnostics for Additive Piano tuning."
        )
    )
    parser.add_argument(
        "organic_probe",
        type=Path,
        help="stereo 32-bit float WAV rendered with --organic-probe",
    )
    parser.add_argument(
        "range_probe",
        type=Path,
        help="stereo 32-bit float WAV rendered with --range-probe",
    )
    parser.add_argument(
        "--baseline-organic",
        type=Path,
        help="older aligned organic-probe WAV used for current-minus-baseline deltas",
    )
    parser.add_argument(
        "--baseline-range",
        type=Path,
        help="older aligned range-probe WAV used for current-minus-baseline deltas",
    )
    parser.add_argument(
        "--report-only",
        action="store_true",
        help="force informational behavior; never fail because of a tuning metric",
    )
    args = parser.parse_args()

    try:
        organic_probe, organic_metrics = analyze_organic(args.organic_probe)
        range_probe, range_metrics, range_decays = analyze_range(args.range_probe)

        baseline_organic_probe = None
        baseline_organic_metrics = None
        if args.baseline_organic is not None:
            baseline_organic_probe, baseline_organic_metrics = analyze_organic(
                args.baseline_organic
            )

        baseline_range_probe = None
        baseline_range_metrics = None
        baseline_range_decays = None
        if args.baseline_range is not None:
            (
                baseline_range_probe,
                baseline_range_metrics,
                baseline_range_decays,
            ) = analyze_range(args.baseline_range)
    except (OSError, ValueError) as error:
        parser.error(str(error))
        return

    print("Additive Piano digitality tuning report")
    print_probe_header("Organic probe", organic_probe)
    print_probe_header("Range probe", range_probe)
    if baseline_organic_probe is not None:
        print_probe_header("Baseline organic", baseline_organic_probe)
    if baseline_range_probe is not None:
        print_probe_header("Baseline range", baseline_range_probe)

    print_metrics("Equal strikes and long-note behavior", organic_metrics, baseline_organic_metrics)
    print_range_decay_table(range_decays, baseline_range_decays)
    print_metrics("Cross-register and C7 behavior", range_metrics, baseline_range_metrics)

    if args.report_only:
        print("\nRESULT report-only: valid analysis; tuning gates are disabled.")
    else:
        print("\nRESULT informational: no hard digitality gates are configured yet.")


if __name__ == "__main__":
    main()
