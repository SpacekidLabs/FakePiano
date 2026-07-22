#!/usr/bin/env python3
"""Compare aligned pedal-down and pedal-up sympathetic-resonance probes.

Both WAVs are expected to come from AdditivePianoRender --sympathetic-probe.
The second must additionally use --pedal-up-reference. C3 and G3 donors remain
physically held throughout every measurement window, so subtracting the two
renders isolates pedal-enabled passive response rather than ordinary sustain.

The thresholds are engineering targets for the v0.5 prototype, not universal
measurements of acoustic pianos. This utility intentionally depends only on
NumPy.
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


EPSILON = 1.0e-30
BELOW_FLOOR_DB = -240.0


@dataclass(frozen=True)
class Donor:
    name: str
    midi_note: int
    onset: float


DONORS = (
    Donor("C3", 48, 0.50),
    Donor("G3", 55, 4.00),
)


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
    precision: int = 1


@dataclass(frozen=True)
class DonorMetrics:
    donor: Donor
    leakage_db: float
    late_residual_db: float
    buildup_db: float
    peak_time_ms: float
    harmonic_concentration: float
    response_detected: bool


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


def amplitude_ratio_db(numerator: float, denominator: float) -> float:
    if denominator <= EPSILON:
        raise ValueError("pedal-up donor reference is below the analysis floor")
    if numerator <= denominator * 1.0e-12:
        return BELOW_FLOOR_DB
    return 20.0 * math.log10(numerator / denominator)


def normalized_buildup_db(
    late_residual: float,
    late_core: float,
    early_residual: float,
    early_core: float,
) -> float:
    late_floor = max(late_core * 1.0e-12, EPSILON)
    early_floor = max(early_core * 1.0e-12, EPSILON)
    if late_residual <= late_floor:
        return BELOW_FLOOR_DB
    if early_residual <= early_floor:
        return 120.0
    late_ratio = late_residual / max(late_core, EPSILON)
    early_ratio = early_residual / max(early_core, EPSILON)
    return 20.0 * math.log10(late_ratio / early_ratio)


def power_spectrum(signal: np.ndarray, sample_rate: int) -> tuple[np.ndarray, np.ndarray]:
    centered = np.asarray(signal, dtype=np.float64) - np.mean(signal, axis=0)
    window = np.hanning(len(centered))[:, None]
    transform = np.fft.rfft(centered * window, axis=0)
    power = np.sum(np.abs(transform) ** 2, axis=1)
    frequencies = np.fft.rfftfreq(len(centered), 1.0 / sample_rate)
    return frequencies, power


def midi_frequency(midi_note: int) -> float:
    return 440.0 * 2.0 ** ((midi_note - 69.0) / 12.0)


def partial_frequency(midi_note: int, partial: int) -> float:
    distance = float(midi_note - 60)
    inharmonicity = 0.000065 + 0.00000014 * distance * distance
    return midi_frequency(midi_note) * partial * math.sqrt(
        1.0 + inharmonicity * partial * partial
    )


def harmonic_concentration(
    residual: np.ndarray,
    sample_rate: int,
    donor: Donor,
    response_floor: float,
) -> float:
    if stereo_rms(residual) <= response_floor:
        return 0.0

    frequencies, power = power_spectrum(residual, sample_rate)
    audible = (frequencies >= 80.0) & (frequencies <= 4000.0)
    total = float(np.sum(power[audible]))
    if total <= EPSILON:
        return 0.0

    harmonic = np.zeros(len(frequencies), dtype=bool)
    for partial in range(1, 64):
        center = partial_frequency(donor.midi_note, partial)
        if center > 4000.0:
            break
        harmonic |= np.abs(frequencies - center) <= 10.0
    return float(np.sum(power[harmonic & audible])) / total


def response_peak_time_ms(
    residual: np.ndarray,
    pedal_up: np.ndarray,
    sample_rate: int,
    donor: Donor,
) -> tuple[float, bool]:
    centers = np.arange(0.02, 1.0001, 0.01)
    levels = []
    for center in centers:
        frame = extract_interval(
            residual,
            sample_rate,
            donor.onset + center - 0.02,
            donor.onset + center + 0.02,
        )
        levels.append(stereo_rms(frame))

    core = stereo_rms(
        extract_interval(
            pedal_up, sample_rate, donor.onset + 0.30, donor.onset + 1.00
        )
    )
    peak_index = int(np.argmax(levels))
    detected = levels[peak_index] > max(core * 1.0e-12, EPSILON)
    return (float(centers[peak_index] * 1000.0) if detected else 0.0), detected


def donor_metrics(
    residual: np.ndarray,
    pedal_up: np.ndarray,
    sample_rate: int,
    donor: Donor,
) -> DonorMetrics:
    early_residual = extract_interval(
        residual, sample_rate, donor.onset, donor.onset + 0.05
    )
    early_core = extract_interval(
        pedal_up, sample_rate, donor.onset, donor.onset + 0.05
    )
    leakage_residual = extract_interval(
        residual, sample_rate, donor.onset, donor.onset + 0.03
    )
    leakage_core = extract_interval(
        pedal_up, sample_rate, donor.onset, donor.onset + 0.03
    )
    build_residual = extract_interval(
        residual, sample_rate, donor.onset + 0.25, donor.onset + 0.70
    )
    build_core = extract_interval(
        pedal_up, sample_rate, donor.onset + 0.25, donor.onset + 0.70
    )
    late_residual = extract_interval(
        residual, sample_rate, donor.onset + 0.30, donor.onset + 1.00
    )
    late_core = extract_interval(
        pedal_up, sample_rate, donor.onset + 0.30, donor.onset + 1.00
    )

    early_core_rms = stereo_rms(early_core)
    late_core_rms = stereo_rms(late_core)
    leakage_db = amplitude_ratio_db(stereo_rms(leakage_residual), stereo_rms(leakage_core))
    late_db = amplitude_ratio_db(stereo_rms(late_residual), late_core_rms)
    buildup_db = normalized_buildup_db(
        stereo_rms(build_residual),
        stereo_rms(build_core),
        stereo_rms(early_residual),
        early_core_rms,
    )
    peak_time_ms, response_detected = response_peak_time_ms(
        residual, pedal_up, sample_rate, donor
    )
    concentration = harmonic_concentration(
        late_residual,
        sample_rate,
        donor,
        max(late_core_rms * 1.0e-12, EPSILON),
    )
    return DonorMetrics(
        donor=donor,
        leakage_db=leakage_db,
        late_residual_db=late_db,
        buildup_db=buildup_db,
        peak_time_ms=peak_time_ms,
        harmonic_concentration=concentration,
        response_detected=response_detected,
    )


def classify(
    label: str,
    value: float,
    unit: str,
    target: Bounds,
    hard: Bounds,
    precision: int = 1,
) -> GateResult:
    if target.contains(value):
        status = "PASS"
    elif hard.contains(value):
        status = "WARN"
    else:
        status = "FAIL"
    return GateResult(status, label, value, unit, target, hard, precision)


def format_value(value: float, unit: str, precision: int) -> str:
    if not math.isfinite(value):
        return "n/a"
    if unit == "%":
        return f"{100.0 * value:.{precision}f}%"
    return f"{value:.{precision}f}{unit}"


def format_bounds(bounds: Bounds, unit: str, precision: int) -> str:
    if bounds.low is not None and bounds.high is not None:
        return (
            f"{format_value(bounds.low, unit, precision)}.."
            f"{format_value(bounds.high, unit, precision)}"
        )
    if bounds.low is not None:
        return f">={format_value(bounds.low, unit, precision)}"
    if bounds.high is not None:
        return f"<={format_value(bounds.high, unit, precision)}"
    return "unbounded"


def print_gate(result: GateResult) -> None:
    print(
        f"  {result.status:4s} {result.label:31s} "
        f"{format_value(result.value, result.unit, result.precision):>11s}  "
        f"target {format_bounds(result.target, result.unit, result.precision)}; "
        f"hard {format_bounds(result.hard, result.unit, result.precision)}"
    )


def summarize_status(statuses: Iterable[str]) -> str:
    statuses = list(statuses)
    if "FAIL" in statuses:
        return "FAIL"
    if "WARN" in statuses:
        return "WARN"
    return "PASS"


def analyze(pedal_down_path: Path, pedal_up_path: Path) -> str:
    sample_rate, pedal_down = read_float_wav(pedal_down_path)
    up_sample_rate, pedal_up = read_float_wav(pedal_up_path)
    if sample_rate != up_sample_rate:
        raise ValueError(
            "pedal-down and pedal-up probes must have the same sample rate "
            f"({sample_rate} != {up_sample_rate})"
        )
    if pedal_down.shape != pedal_up.shape:
        raise ValueError("pedal-down and pedal-up probes must have identical frame counts")
    if len(pedal_down) / sample_rate < 5.05:
        raise ValueError("sympathetic probes are too short for the expected donor layout")

    down_float = np.asarray(pedal_down, dtype=np.float64)
    up_float = np.asarray(pedal_up, dtype=np.float64)
    residual = down_float - up_float
    metrics = [
        donor_metrics(residual, up_float, sample_rate, donor)
        for donor in DONORS
    ]

    gates: list[GateResult] = []
    for metric in metrics:
        prefix = metric.donor.name
        gates.extend(
            [
                classify(
                    f"{prefix} first-30ms leakage",
                    metric.leakage_db,
                    "dB",
                    Bounds(None, -35.0),
                    Bounds(None, -28.0),
                ),
                classify(
                    f"{prefix} residual/core 300-1000ms",
                    metric.late_residual_db,
                    "dB",
                    Bounds(-36.5, -20.0),
                    Bounds(-48.0, -14.0),
                ),
                classify(
                    f"{prefix} late/early build-up",
                    metric.buildup_db,
                    "dB",
                    Bounds(6.0, None),
                    Bounds(3.0, None),
                ),
                classify(
                    f"{prefix} residual peak time",
                    metric.peak_time_ms,
                    "ms",
                    Bounds(80.0, 700.0),
                    Bounds(50.0, 1000.0),
                    0,
                ),
                classify(
                    f"{prefix} harmonic concentration",
                    metric.harmonic_concentration,
                    "%",
                    Bounds(0.65, 1.000001),
                    Bounds(0.50, 1.000001),
                ),
            ]
        )

    if all(metric.response_detected for metric in metrics):
        donor_balance = abs(metrics[0].late_residual_db - metrics[1].late_residual_db)
    else:
        donor_balance = math.inf
    gates.append(
        classify(
            "C3/G3 response balance",
            donor_balance,
            "dB",
            Bounds(0.0, 9.0),
            Bounds(0.0, 15.0),
        )
    )

    print(f"Pedal-down probe: {pedal_down_path}")
    print(f"Pedal-up reference: {pedal_up_path}")
    print(
        f"sampleRate={sample_rate} channels={pedal_down.shape[1]} "
        f"duration={len(pedal_down) / sample_rate:.3f}s"
    )
    print(
        "residual=pedal-down minus pedal-up; donors remain held through 1000ms; "
        "spectra sum channel powers"
    )

    print("\nDonor diagnostics")
    for metric in metrics:
        detection = "detected" if metric.response_detected else "below aligned render floor"
        print(
            f"  {metric.donor.name}: response {detection}; "
            f"late={metric.late_residual_db:.1f}dB "
            f"build={metric.buildup_db:.1f}dB "
            f"peak={metric.peak_time_ms:.0f}ms "
            f"harmonic={100.0 * metric.harmonic_concentration:.1f}%"
        )

    print("\nSympathetic engineering gates")
    for gate in gates:
        print_gate(gate)

    overall = summarize_status(gate.status for gate in gates)
    counts = {
        status: sum(gate.status == status for gate in gates)
        for status in ("PASS", "WARN", "FAIL")
    }
    print(
        f"\nOVERALL {overall}  "
        f"({counts['PASS']} pass, {counts['WARN']} warn, {counts['FAIL']} fail)"
    )
    if overall == "FAIL" and not any(metric.response_detected for metric in metrics):
        print(
            "No pre-release pedal-dependent response was measurable. This is the "
            "expected result before passive-string coupling is implemented."
        )
    elif overall == "FAIL":
        print("At least one sympathetic-response metric crosses a hard engineering bound.")
    elif overall == "WARN":
        print("A response is measurable, but at least one metric misses its preferred target.")
    else:
        print("Both donors produce bounded, delayed, harmonically related sympathetic response.")
    return overall


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Compare aligned Additive Piano sympathetic pedal-down/up probes."
    )
    parser.add_argument("pedal_down_wav", type=Path)
    parser.add_argument("pedal_up_reference_wav", type=Path)
    parser.add_argument(
        "--report-only",
        action="store_true",
        help="always exit zero after a valid analysis, even when a hard gate fails",
    )
    args = parser.parse_args()

    try:
        overall = analyze(args.pedal_down_wav, args.pedal_up_reference_wav)
    except (OSError, ValueError) as error:
        parser.error(str(error))
        return

    if overall == "FAIL" and not args.report_only:
        sys.exit(1)


if __name__ == "__main__":
    main()
