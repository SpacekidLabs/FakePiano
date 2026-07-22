#!/usr/bin/env python3
"""Analyze the long-note section of an Additive Piano organicity probe.

The expected probe layout is emitted by AdditivePianoRender --organic-probe:
an 0.82-velocity C4 starts at 9.5 seconds and remains held for six seconds.
This utility deliberately depends only on NumPy.  Its thresholds are engineering
targets for this instrument's canonical felt-piano voicing, not universal
measurements of acoustic pianos.
"""

from __future__ import annotations

import argparse
import math
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

import numpy as np


LONG_NOTE_ON = 9.5
REPEATED_STRIKE_ONSETS = tuple(0.5 + 1.05 * index for index in range(8))
CHORD_RELEASE = 19.25
CHECKPOINTS = (1.0, 2.0)
CHECKPOINT_OFFSETS = (-0.2, -0.1, 0.0, 0.1, 0.2)
CHECKPOINT_WINDOW_SECONDS = 0.4
MIDDLE_C_SEARCH = (245.0, 278.0)
MIDDLE_C_INHARMONICITY = 0.000065
PARTIAL_COUNT = 8
PARTIAL_HALF_BAND_HZ = 8.0
EPSILON = 1.0e-30


@dataclass(frozen=True)
class Bounds:
    low: float | None = None
    high: float | None = None

    def contains(self, value: float) -> bool:
        if not math.isfinite(value):
            return False
        if self.low is not None and value < self.low:
            return False
        if self.high is not None and value > self.high:
            return False
        return True


@dataclass(frozen=True)
class GateResult:
    status: str
    label: str
    value: float
    unit: str
    target: Bounds
    hard: Bounds
    precision: int = 2


@dataclass(frozen=True)
class CheckpointMetrics:
    age: float
    f0: float
    profile: np.ndarray
    h23: float
    entropy: float
    harmonic_centroid: float
    upper_share: float
    rms: float


@dataclass(frozen=True)
class MotionMetrics:
    partial: int
    median_share: float
    residual_std_db: float
    residual_peak_to_peak_db: float


@dataclass(frozen=True)
class SpectralDiagnostics:
    centroid_hz: float
    selected_share_db: float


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
        chunk_start = position + 8
        chunk_end = chunk_start + chunk_size
        if chunk_end > len(contents):
            raise ValueError(f"{path} contains a truncated WAV chunk")
        chunk = contents[chunk_start:chunk_end]
        if chunk_id == b"fmt ":
            if len(chunk) < 16:
                raise ValueError(f"{path} contains a truncated fmt chunk")
            _, channels, sample_rate = struct.unpack_from("<HHI", chunk, 0)
            bits = struct.unpack_from("<H", chunk, 14)[0]
        elif chunk_id == b"data":
            audio = chunk
        position = chunk_end + (chunk_size & 1)

    if channels != 2 or bits != 32 or audio is None or sample_rate is None:
        raise ValueError("expected a stereo 32-bit float WAV")

    samples = np.frombuffer(audio, dtype="<f4")
    if len(samples) % channels != 0:
        raise ValueError(f"{path} contains an incomplete interleaved audio frame")
    return sample_rate, samples.reshape(-1, channels)


def extract_centered(
    audio: np.ndarray,
    sample_rate: int,
    center_seconds: float,
    duration_seconds: float,
) -> np.ndarray:
    start = int(round((center_seconds - 0.5 * duration_seconds) * sample_rate))
    end = start + int(round(duration_seconds * sample_rate))
    if start < 0 or end > len(audio) or end <= start:
        raise ValueError(
            f"analysis window {center_seconds:.3f}s +/- {0.5 * duration_seconds:.3f}s "
            "falls outside the WAV"
        )
    return audio[start:end]


def extract_interval(
    audio: np.ndarray,
    sample_rate: int,
    start_seconds: float,
    end_seconds: float,
) -> np.ndarray:
    start = int(round(start_seconds * sample_rate))
    end = int(round(end_seconds * sample_rate))
    if start < 0 or end > len(audio) or end <= start:
        raise ValueError(
            f"analysis interval {start_seconds:.3f}s..{end_seconds:.3f}s "
            "falls outside the WAV"
        )
    return audio[start:end]


def stereo_rms(signal: np.ndarray) -> float:
    return float(np.sqrt(np.mean(np.asarray(signal, dtype=np.float64) ** 2)))


def power_spectrum(signal: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    centered = np.asarray(signal, dtype=np.float64) - np.mean(signal, axis=0)
    window = np.hanning(len(centered))[:, None]
    transform = np.fft.rfft(centered * window, axis=0)
    power = np.sum(np.abs(transform) ** 2, axis=1)
    frequencies = np.fft.rfftfreq(len(centered), 1.0 / sample_rate)
    return frequencies, power


def decibels_from_power_ratio(numerator: float, denominator: float) -> float:
    return 10.0 * math.log10(max(numerator, EPSILON) / max(denominator, EPSILON))


def decibels_from_amplitude_ratio(numerator: float, denominator: float) -> float:
    return 20.0 * math.log10(max(numerator, EPSILON) / max(denominator, EPSILON))


def crest_factor(signal: np.ndarray) -> float:
    return float(np.max(np.abs(signal))) / max(stereo_rms(signal), EPSILON)


def spectral_diagnostics(
    signal: np.ndarray,
    sample_rate: int,
    selected_low_hz: float,
    selected_high_hz: float,
) -> SpectralDiagnostics:
    frequencies, power = power_spectrum(signal, sample_rate)
    audible = (frequencies >= 50.0) & (frequencies <= 8000.0)
    selected = (
        (frequencies >= selected_low_hz)
        & (frequencies <= selected_high_hz)
    )
    total = float(np.sum(power[audible]))
    if total <= EPSILON:
        raise ValueError("mechanics residual is below the spectral analysis floor")
    centroid = float(np.sum(frequencies[audible] * power[audible]) / total)
    share_db = decibels_from_power_ratio(float(np.sum(power[selected])), total)
    return SpectralDiagnostics(centroid, share_db)


def detect_fundamental(frequencies: np.ndarray, power: np.ndarray) -> float:
    selected = (frequencies >= MIDDLE_C_SEARCH[0]) & (frequencies <= MIDDLE_C_SEARCH[1])
    if not np.any(selected) or float(np.sum(power[selected])) <= EPSILON:
        raise ValueError("could not find an audible C4 fundamental in the long-note window")
    return float(frequencies[selected][np.argmax(power[selected])])


def partial_frequency(fundamental: float, partial: int) -> float:
    numerator = 1.0 + MIDDLE_C_INHARMONICITY * partial * partial
    denominator = 1.0 + MIDDLE_C_INHARMONICITY
    return fundamental * partial * math.sqrt(numerator / denominator)


def band_energy_with_floor_subtraction(
    frequencies: np.ndarray,
    power: np.ndarray,
    center: float,
) -> float:
    distance = np.abs(frequencies - center)
    main = distance <= PARTIAL_HALF_BAND_HZ
    side = (distance >= 12.0) & (distance <= 24.0)
    if not np.any(main):
        return 0.0

    raw_energy = float(np.sum(power[main]))
    local_floor = float(np.median(power[side])) if np.any(side) else 0.0
    corrected = raw_energy - local_floor * int(np.count_nonzero(main))
    return max(0.0, corrected)


def harmonic_profile(signal: np.ndarray, sample_rate: int) -> tuple[float, np.ndarray]:
    frequencies, power = power_spectrum(signal, sample_rate)
    fundamental = detect_fundamental(frequencies, power)
    energies = np.array(
        [
            band_energy_with_floor_subtraction(
                frequencies, power, partial_frequency(fundamental, partial)
            )
            for partial in range(1, PARTIAL_COUNT + 1)
        ],
        dtype=np.float64,
    )
    total = float(np.sum(energies))
    if total <= EPSILON:
        raise ValueError("long-note harmonic energy is below the analysis floor")
    return fundamental, energies / total


def normalized_entropy(profile: np.ndarray) -> float:
    positive = profile[profile > 0.0]
    if len(positive) <= 1:
        return 0.0
    return float(-np.sum(positive * np.log(positive)) / math.log(PARTIAL_COUNT))


def checkpoint_metrics(
    audio: np.ndarray,
    sample_rate: int,
    note_on: float,
    age: float,
) -> CheckpointMetrics:
    profiles: list[np.ndarray] = []
    fundamentals: list[float] = []
    rms_values: list[float] = []

    for offset in CHECKPOINT_OFFSETS:
        signal = extract_centered(
            audio,
            sample_rate,
            note_on + age + offset,
            CHECKPOINT_WINDOW_SECONDS,
        )
        fundamental, profile = harmonic_profile(signal, sample_rate)
        fundamentals.append(fundamental)
        profiles.append(profile)
        rms_values.append(stereo_rms(signal))

    representative = np.median(np.stack(profiles), axis=0)
    representative /= max(float(np.sum(representative)), EPSILON)
    partial_numbers = np.arange(1, PARTIAL_COUNT + 1, dtype=np.float64)
    return CheckpointMetrics(
        age=age,
        f0=float(np.median(fundamentals)),
        profile=representative,
        h23=float(representative[1] + representative[2]),
        entropy=normalized_entropy(representative),
        harmonic_centroid=float(np.sum(partial_numbers * representative)),
        upper_share=float(np.sum(representative[3:])),
        rms=float(np.median(rms_values)),
    )


def rms_at_age(
    audio: np.ndarray,
    sample_rate: int,
    note_on: float,
    age: float,
    duration: float = 0.1,
) -> float:
    return stereo_rms(extract_centered(audio, sample_rate, note_on + age, duration))


def decay_slope(
    audio: np.ndarray,
    sample_rate: int,
    note_on: float,
    start_age: float,
    end_age: float,
) -> float:
    ages = np.arange(start_age, end_age + 0.0001, 0.05)
    levels = np.array(
        [20.0 * math.log10(max(rms_at_age(audio, sample_rate, note_on, age), EPSILON))
         for age in ages],
        dtype=np.float64,
    )
    return float(np.polyfit(ages, levels, 1)[0])


def low_partial_motion(
    audio: np.ndarray,
    sample_rate: int,
    note_on: float,
) -> list[MotionMetrics]:
    ages = np.arange(0.5, 2.5001, 0.025)
    profiles: list[np.ndarray] = []
    energies: list[np.ndarray] = []

    for age in ages:
        signal = extract_centered(audio, sample_rate, note_on + age, 0.15)
        frequencies, power = power_spectrum(signal, sample_rate)
        fundamental = detect_fundamental(frequencies, power)
        frame_energies = np.array(
            [
                band_energy_with_floor_subtraction(
                    frequencies, power, partial_frequency(fundamental, partial)
                )
                for partial in range(1, PARTIAL_COUNT + 1)
            ],
            dtype=np.float64,
        )
        energies.append(frame_energies)
        profiles.append(frame_energies / max(float(np.sum(frame_energies)), EPSILON))

    energy_array = np.stack(energies)
    profile_array = np.stack(profiles)
    results: list[MotionMetrics] = []
    for partial_index in range(3):
        level_db = 10.0 * np.log10(np.maximum(energy_array[:, partial_index], EPSILON))
        trend = np.polyval(np.polyfit(ages, level_db, 2), ages)
        residual = level_db - trend
        results.append(
            MotionMetrics(
                partial=partial_index + 1,
                median_share=float(np.median(profile_array[:, partial_index])),
                residual_std_db=float(np.std(residual)),
                residual_peak_to_peak_db=float(np.ptp(residual)),
            )
        )
    return results


def classify(
    label: str,
    value: float,
    unit: str,
    target: Bounds,
    hard: Bounds,
    precision: int = 2,
) -> GateResult:
    if target.contains(value):
        status = "PASS"
    elif hard.contains(value):
        status = "WARN"
    else:
        status = "FAIL"
    return GateResult(status, label, value, unit, target, hard, precision)


def format_value(value: float, unit: str, precision: int) -> str:
    if unit == "%":
        return f"{100.0 * value:.{precision}f}%"
    if unit == "ratio":
        return f"{value:.{precision}f}x"
    return f"{value:.{precision}f}{unit}"


def format_bound(value: float, unit: str, precision: int) -> str:
    return format_value(value, unit, precision)


def format_bounds(bounds: Bounds, unit: str, precision: int) -> str:
    if bounds.low is not None and bounds.high is not None:
        return (
            f"{format_bound(bounds.low, unit, precision)}.."
            f"{format_bound(bounds.high, unit, precision)}"
        )
    if bounds.low is not None:
        return f">={format_bound(bounds.low, unit, precision)}"
    if bounds.high is not None:
        return f"<={format_bound(bounds.high, unit, precision)}"
    return "unbounded"


def print_gate(result: GateResult) -> None:
    value = format_value(result.value, result.unit, result.precision)
    target = format_bounds(result.target, result.unit, result.precision)
    hard = format_bounds(result.hard, result.unit, result.precision)
    print(
        f"  {result.status:4s} {result.label:30s} {value:>11s}  "
        f"target {target}; hard {hard}"
    )


def print_profile(metrics: CheckpointMetrics) -> None:
    partials = " ".join(
        f"H{index + 1}={100.0 * share:.2f}%"
        for index, share in enumerate(metrics.profile)
    )
    print(f"  {metrics.age:.0f}s profile: {partials}")


def motion_status(metrics: MotionMetrics) -> tuple[str, str]:
    if metrics.median_share < 0.005:
        return "SKIP", "median share below 0.50%"
    if metrics.residual_std_db > 3.0 or metrics.residual_peak_to_peak_db > 12.0:
        return "FAIL", "excessive beating/modulation"
    if 0.15 <= metrics.residual_std_db <= 1.5 and metrics.residual_peak_to_peak_db <= 6.0:
        return "PASS", "bounded organic motion"
    if metrics.residual_std_db < 0.15:
        return "WARN", "very static envelope"
    return "WARN", "strong but still bounded motion"


def summarize_status(statuses: Iterable[str]) -> str:
    statuses = list(statuses)
    if "FAIL" in statuses:
        return "FAIL"
    if "WARN" in statuses:
        return "WARN"
    return "PASS"


def analyze_mechanics_comparison(
    default_path: Path,
    mechanics_off_path: Path,
    note_on: float,
) -> tuple[str, list[GateResult]]:
    sample_rate, default_audio = read_float_wav(default_path)
    off_sample_rate, mechanics_off_audio = read_float_wav(mechanics_off_path)
    if sample_rate != off_sample_rate:
        raise ValueError(
            "default and Mechanics-off probes must have the same sample rate "
            f"({sample_rate} != {off_sample_rate})"
        )
    if default_audio.shape != mechanics_off_audio.shape:
        raise ValueError(
            "default and Mechanics-off probes must contain the same number of frames"
        )
    if len(default_audio) / sample_rate < CHORD_RELEASE + 0.4:
        raise ValueError("mechanics comparison requires the complete organic-probe layout")

    default_float = np.asarray(default_audio, dtype=np.float64)
    mechanics_off_float = np.asarray(mechanics_off_audio, dtype=np.float64)
    residual = default_float - mechanics_off_float
    if stereo_rms(residual) <= 1.0e-12:
        raise ValueError(
            "default and Mechanics-off probes are identical; check the renderer flags"
        )

    attack = extract_interval(
        mechanics_off_float, sample_rate, note_on, note_on + 0.04
    )
    attack_frequencies, attack_power = power_spectrum(attack, sample_rate)
    attack_audible = (
        (attack_frequencies >= 80.0) & (attack_frequencies <= 8000.0)
    )
    harmonic_mask = np.zeros(len(attack_frequencies), dtype=bool)
    nominal_middle_c = 440.0 * 2.0 ** ((60.0 - 69.0) / 12.0)
    for partial in range(1, 40):
        center = partial_frequency(nominal_middle_c, partial)
        if center > 8000.0:
            break
        harmonic_mask |= np.abs(attack_frequencies - center) <= 35.0
    attack_total_power = float(np.sum(attack_power[attack_audible]))
    if attack_total_power <= EPSILON:
        raise ValueError("Mechanics-off attack is below the analysis floor")
    harmonic_capture = (
        float(np.sum(attack_power[harmonic_mask & attack_audible]))
        / attack_total_power
    )
    attack_high = (
        (attack_frequencies >= 4000.0) & (attack_frequencies <= 8000.0)
    )
    attack_high_share_db = decibels_from_power_ratio(
        float(np.sum(attack_power[attack_high])), attack_total_power
    )

    periodic = extract_interval(
        mechanics_off_float, sample_rate, note_on + 0.005, note_on + 0.030
    )
    periodic = periodic - np.mean(periodic, axis=0)
    periodic_energy = float(np.sum(periodic * periodic))
    if periodic_energy <= EPSILON:
        raise ValueError("Mechanics-off pitched attack is below the analysis floor")
    correlations: list[float] = []
    minimum_lag = int(math.floor(sample_rate / MIDDLE_C_SEARCH[1]))
    maximum_lag = int(math.ceil(sample_rate / MIDDLE_C_SEARCH[0]))
    for lag in range(minimum_lag, maximum_lag + 1):
        leading = periodic[:-lag]
        trailing = periodic[lag:]
        denominator = math.sqrt(
            float(np.sum(leading * leading)) * float(np.sum(trailing * trailing))
        )
        if denominator > EPSILON:
            correlations.append(float(np.sum(leading * trailing)) / denominator)
    pitch_autocorrelation = max(correlations) if correlations else 0.0
    first_difference_ratio = math.sqrt(
        float(np.sum(np.diff(periodic, axis=0) ** 2)) / periodic_energy
    )

    keybed_ratios_db: list[float] = []
    keybed_crests: list[float] = []
    keybed_centroids: list[float] = []
    keybed_high_shares_db: list[float] = []
    for onset in REPEATED_STRIKE_ONSETS:
        event_residual = extract_interval(residual, sample_rate, onset, onset + 0.04)
        tonal_reference = extract_interval(
            mechanics_off_float, sample_rate, onset, onset + 0.04
        )
        keybed_ratios_db.append(
            decibels_from_amplitude_ratio(
                stereo_rms(event_residual), stereo_rms(tonal_reference)
            )
        )
        keybed_crests.append(crest_factor(event_residual))
        diagnostics = spectral_diagnostics(
            event_residual, sample_rate, 1500.0, 8000.0
        )
        keybed_centroids.append(diagnostics.centroid_hz)
        keybed_high_shares_db.append(diagnostics.selected_share_db)

    release_residual = extract_interval(
        residual, sample_rate, CHORD_RELEASE, CHORD_RELEASE + 0.05
    )
    release_reference = extract_interval(
        mechanics_off_float, sample_rate, CHORD_RELEASE - 0.25, CHORD_RELEASE - 0.05
    )
    release_ratio_db = decibels_from_amplitude_ratio(
        stereo_rms(release_residual), stereo_rms(release_reference)
    )
    release_crest = crest_factor(release_residual)
    release_spectrum = spectral_diagnostics(
        release_residual, sample_rate, 300.0, 1500.0
    )

    gates = [
        classify(
            "off attack harmonic capture",
            harmonic_capture,
            "%",
            Bounds(0.85, 1.000001),
            Bounds(0.80, 1.000001),
        ),
        classify(
            "off attack pitch autocorr",
            pitch_autocorrelation,
            "",
            Bounds(0.80, 1.000001),
            Bounds(0.75, 1.000001),
            3,
        ),
        classify(
            "off attack first-difference",
            first_difference_ratio,
            "ratio",
            Bounds(0.0, 0.15),
            Bounds(0.0, 0.25),
            3,
        ),
        classify(
            "off attack 4-8k share",
            attack_high_share_db,
            "dB",
            Bounds(None, -35.0),
            Bounds(None, -30.0),
            1,
        ),
        classify(
            "keybed residual/core",
            float(np.median(keybed_ratios_db)),
            "dB",
            Bounds(-32.0, -22.0),
            Bounds(-40.0, -14.0),
            1,
        ),
        classify(
            "keybed residual crest",
            float(np.median(keybed_crests)),
            "ratio",
            Bounds(4.0, 8.0),
            Bounds(2.0, 12.0),
            2,
        ),
        classify(
            "keybed spectral centroid",
            float(np.median(keybed_centroids)),
            "Hz",
            Bounds(550.0, 850.0),
            Bounds(350.0, 1200.0),
            0,
        ),
        classify(
            "keybed 1.5-8k share",
            float(np.median(keybed_high_shares_db)),
            "dB",
            Bounds(-28.0, -14.0),
            Bounds(-38.0, -8.0),
            1,
        ),
        classify(
            "release residual/pre-release",
            release_ratio_db,
            "dB",
            Bounds(-14.0, -6.0),
            Bounds(-18.0, -4.0),
            1,
        ),
        classify(
            "release residual crest",
            release_crest,
            "ratio",
            Bounds(2.5, 6.5),
            Bounds(1.5, 10.0),
            2,
        ),
        classify(
            "release spectral centroid",
            release_spectrum.centroid_hz,
            "Hz",
            Bounds(80.0, 300.0),
            Bounds(50.0, 500.0),
            0,
        ),
        classify(
            "release 300-1500Hz share",
            release_spectrum.selected_share_db,
            "dB",
            Bounds(-22.0, -8.0),
            Bounds(-30.0, -4.0),
            1,
        ),
    ]

    print(f"\nMechanics comparison: {mechanics_off_path}")
    print(
        "attack uses the Mechanics-off long C4; keybed values are medians of "
        "eight equal strikes; residual=default minus Mechanics-off"
    )
    print("\nMechanics and non-noise attack gates")
    for gate in gates:
        print_gate(gate)

    overall = summarize_status(gate.status for gate in gates)
    counts = {
        status: sum(gate.status == status for gate in gates)
        for status in ("PASS", "WARN", "FAIL")
    }
    print(
        f"\nMECHANICS {overall}  "
        f"({counts['PASS']} pass, {counts['WARN']} warn, {counts['FAIL']} fail)"
    )
    return overall, gates


def analyze(path: Path, note_on: float) -> tuple[str, list[GateResult]]:
    sample_rate, audio = read_float_wav(path)
    required_duration = note_on + 2.5 + 0.5 * CHECKPOINT_WINDOW_SECONDS
    if len(audio) / sample_rate < required_duration:
        raise ValueError(
            f"organic probe must be at least {required_duration:.2f}s long for this layout"
        )

    checkpoints = {
        age: checkpoint_metrics(audio, sample_rate, note_on, age)
        for age in CHECKPOINTS
    }
    one = checkpoints[1.0]
    two = checkpoints[2.0]
    persistence = two.h23 / max(one.h23, EPSILON)
    profile_variation = 0.5 * float(np.sum(np.abs(one.profile - two.profile)))
    rms_drop_db = 20.0 * math.log10(max(one.rms, EPSILON) / max(two.rms, EPSILON))
    early_slope = decay_slope(audio, sample_rate, note_on, 0.15, 0.65)
    late_slope = decay_slope(audio, sample_rate, note_on, 1.5, 2.8)
    slope_ratio = abs(late_slope) / max(abs(early_slope), EPSILON)

    gates = [
        classify("H2+H3 share @ 1s", one.h23, "%", Bounds(0.04, 0.15), Bounds(0.03, 0.20)),
        classify("H2+H3 share @ 2s", two.h23, "%", Bounds(0.02, 0.08), Bounds(0.01, 0.12)),
        classify("H2+H3 persistence 2s/1s", persistence, "ratio", Bounds(0.35, 1.0), Bounds(0.25, 1.5)),
        classify("harmonic entropy @ 1s", one.entropy, "", Bounds(0.09, 0.28), Bounds(0.06, 0.38), 3),
        classify("harmonic entropy @ 2s", two.entropy, "", Bounds(0.05, 0.20), Bounds(0.025, 0.30), 3),
        classify("harmonic centroid @ 1s", one.harmonic_centroid, "", Bounds(1.06, 1.30), Bounds(1.035, 1.45), 3),
        classify("harmonic centroid @ 2s", two.harmonic_centroid, "", Bounds(1.03, 1.18), Bounds(1.015, 1.30), 3),
        classify("H4-H8 share @ 1s", one.upper_share, "%", Bounds(0.0, 0.04), Bounds(0.0, 0.08)),
        classify("H4-H8 share @ 2s", two.upper_share, "%", Bounds(0.0, 0.02), Bounds(0.0, 0.04)),
        classify("profile variation 1s->2s", profile_variation, "%", Bounds(0.015, 0.08), Bounds(0.005, 0.15)),
        classify("RMS drop 1s->2s", rms_drop_db, "dB", Bounds(6.0, 18.0), Bounds(3.0, 24.0)),
        classify("early decay slope", early_slope, "dB/s", Bounds(-45.0, -18.0), Bounds(-60.0, -10.0), 1),
        classify("late decay slope", late_slope, "dB/s", Bounds(-18.0, -5.0), Bounds(-25.0, -2.0), 1),
        classify("late/early slope magnitude", slope_ratio, "ratio", Bounds(0.25, 0.80), Bounds(0.10, 1.10)),
    ]

    print(f"Organic probe: {path}")
    print(
        f"sampleRate={sample_rate} channels={audio.shape[1]} "
        f"duration={len(audio) / sample_rate:.3f}s longNoteOn={note_on:.3f}s"
    )
    print(
        "checkpoint estimator: median of five 400ms Hann windows; "
        "stereo powers summed; local spectral floor subtracted"
    )

    print("\nHarmonic profiles")
    print_profile(one)
    print_profile(two)
    print(f"  median f0: 1s={one.f0:.2f}Hz 2s={two.f0:.2f}Hz")

    print("\nEngineering gates")
    for gate in gates:
        print_gate(gate)

    print("\nLow-partial motion (0.5s..2.5s, quadratic trend removed)")
    motion = low_partial_motion(audio, sample_rate, note_on)
    motion_statuses: list[str] = []
    for metric in motion:
        status, explanation = motion_status(metric)
        if status != "SKIP":
            motion_statuses.append(status)
        print(
            f"  {status:4s} H{metric.partial} share={100.0 * metric.median_share:6.2f}% "
            f"rippleStd={metric.residual_std_db:5.2f}dB "
            f"peakToPeak={metric.residual_peak_to_peak_db:5.2f}dB  {explanation}"
        )

    if not any(status == "PASS" for status in motion_statuses):
        print("  WARN no audible low partial showed clearly bounded organic motion")
        motion_statuses.append("WARN")

    overall = summarize_status([gate.status for gate in gates] + motion_statuses)
    counts = {
        status: sum(gate.status == status for gate in gates)
        + sum(motion_status == status for motion_status in motion_statuses)
        for status in ("PASS", "WARN", "FAIL")
    }
    print(
        f"\nOVERALL {overall}  "
        f"({counts['PASS']} pass, {counts['WARN']} warn, {counts['FAIL']} fail)"
    )
    if overall == "FAIL":
        print("The render crosses at least one hard engineering bound.")
    elif overall == "WARN":
        print("No hard bound failed, but one or more metrics miss the preferred voicing target.")
    else:
        print("All measured organicity metrics are inside the preferred engineering targets.")
    return overall, gates


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Analyze the long C4 in an Additive Piano --organic-probe render."
    )
    parser.add_argument("wav", type=Path, help="stereo 32-bit float organic-probe WAV")
    parser.add_argument(
        "--note-on",
        type=float,
        default=LONG_NOTE_ON,
        help=f"long C4 onset in seconds (default: {LONG_NOTE_ON})",
    )
    parser.add_argument(
        "--mechanics-off-wav",
        type=Path,
        help=(
            "aligned --organic-probe --mechanics-off render; enables attack "
            "and mechanics-difference gates"
        ),
    )
    parser.add_argument(
        "--report-only",
        action="store_true",
        help="always exit zero after a valid analysis, even when a hard gate fails",
    )
    args = parser.parse_args()

    try:
        overall, _ = analyze(args.wav, args.note_on)
        if args.mechanics_off_wav is not None:
            mechanics_overall, _ = analyze_mechanics_comparison(
                args.wav, args.mechanics_off_wav, args.note_on
            )
            overall = summarize_status((overall, mechanics_overall))
            print(f"\nCOMBINED {overall}")
    except (OSError, ValueError) as error:
        parser.error(str(error))
        return

    if overall == "FAIL" and not args.report_only:
        sys.exit(1)


if __name__ == "__main__":
    main()
