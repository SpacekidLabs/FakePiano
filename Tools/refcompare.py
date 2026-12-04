#!/usr/bin/env python3
"""Compare FakePiano notes with reference recordings of real pianos.

Measures each note the same way for the reference and for FakePiano, then
writes a side-by-side report (Markdown + plot), so the engine can be tuned
toward measured targets instead of guesses. See FakePiano#10. The recordings
live in refs/ (git-ignored, measure only; see refs/SOURCES.md).

    .venv/bin/python Tools/refcompare.py iowa      refs/iowa-piano        refs/notes-iowa
    .venv/bin/python Tools/refcompare.py steinhoff refs/steinhoff-upright refs/notes-steinhoff
    .venv/bin/python Tools/refcompare.py compare   refs/notes-iowa build/refcompare-iowa [--realism 0.5]

`iowa` turns Piano.<pp|mf|ff>.<Note>.aiff into <dyn>_<midi>.wav, trimmed to the
onset, checking each pitch. `steinhoff` does the same for the TEDAgame upright
(<id>__tedagame__<note>.ogg: one dynamic, written as mf; sharps carry the
name of the natural below, so the pitch decides). `compare` renders the same
notes (matched velocity, one fresh engine per note) with
FakePianoRender --notes, measures both and writes report.md, stats.json and
compare.png / compare.jpg.

Measurements (mono mix, from the onset, over the first --seconds of both):
  f0 and inharmonicity B, fitted from up to 40 partials at 0.1-0.6 s:
    f_k^2 / k^2 = F^2 (1 + B k^2)   (partials searched where the fit so far
    puts them, so stretched bass partials are found),
  partial levels at 50 ms relative to the fundamental (k = 1..12),
  per-partial decay rate in dB/s (fit over 0.1-2 s, above that track's floor),
  two-stage decay of the summed partial energy: early slope (0.05-0.8 s) and
    late slope (1.5 s to the end, while above the floor) - the piano's
    "double decay" from unison coupling and polarisation shows as early much
    steeper than late,
  T60 of the summed partial energy (from the -5 to -35 dB fall, frames >= 2
    periods; extrapolated when the note doesn't fall 35 dB above the floor),
  brightness: partial centroid (sum k*A_k^2 / sum A_k^2, k = 1..12) at 20 ms,
    200 ms and 1 s,
  attack: 10 %-90 % rise of the envelope, in ms.
Only numpy and matplotlib; audio is decoded with ffmpeg.
"""

from __future__ import annotations

import argparse
import json
import math
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, asdict, field
from pathlib import Path

import numpy as np

RATE = 48000
FFMPEG = shutil.which("ffmpeg") or "/opt/homebrew/bin/ffmpeg"
NOTE_NAMES = {"C": 0, "Db": 1, "D": 2, "Eb": 3, "E": 4, "F": 5, "Gb": 6, "G": 7,
              "Ab": 8, "A": 9, "Bb": 10, "B": 11, "C#": 1, "D#": 3, "F#": 6, "G#": 8, "A#": 10}
VELOCITY = {"pp": 0.30, "p": 0.45, "mf": 0.62, "f": 0.82, "ff": 0.95}
DYNAMICS = ("pp", "p", "mf", "f", "ff")
HARMONICS = 12
FIT_PARTIALS = 40
MAX_PARTIAL_HZ = 18000.0
LOWEST, HIGHEST = 36, 96          # FeltPianoEngine::minimumMidiNote / maximumMidiNote
REGISTERS = ((36, 47, "C2-B2"), (48, 59, "C3-B3"), (60, 71, "C4-B4"), (72, 83, "C5-B5"), (84, 96, "C6-C7"))


# ---------------------------------------------------------------- audio io
def load(path: Path) -> np.ndarray:
    """Any file ffmpeg reads -> mono float64 at RATE."""
    out = subprocess.run([FFMPEG, "-v", "error", "-i", str(path), "-ac", "1", "-ar", str(RATE),
                          "-f", "f32le", "-"], capture_output=True, check=True).stdout
    return np.frombuffer(out, dtype=np.float32).astype(np.float64)


def save(path: Path, x: np.ndarray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = np.clip(x, -1, 1).astype(np.float32).tobytes()
    subprocess.run([FFMPEG, "-v", "error", "-y", "-f", "f32le", "-ar", str(RATE), "-ac", "1",
                    "-i", "-", "-c:a", "pcm_s24le", str(path)], input=data, check=True)


def midi_to_hz(m: float) -> float:
    return 440.0 * 2 ** ((m - 69) / 12)


def hz_to_midi(f: float) -> int:
    return round(69 + 12 * math.log2(f / 440.0))


def parse_note(text: str) -> int:
    m = re.fullmatch(r"([A-Ga-g][b#]?)(-?\d)", text)
    if not m:
        raise ValueError(text)
    return 12 * (int(m.group(2)) + 1) + NOTE_NAMES[m.group(1)[0].upper() + m.group(1)[1:]]


def envelope_db(x: np.ndarray, hop: int = 240) -> np.ndarray:
    """RMS per frame, in dB."""
    n = len(x) // hop
    frames = x[: n * hop].reshape(n, hop)
    return 10 * np.log10(np.mean(frames ** 2, axis=1) + 1e-20)


def trim_to_onset(x: np.ndarray) -> np.ndarray:
    """Cut to 2 ms before the strike. Walks back from the loudest 5 ms frame to
    where the level meets the noise before it (Iowa pp notes sit only ~20 dB
    above their hiss, so a fixed fraction of the peak would fire on noise)."""
    hop = 240
    env = envelope_db(x, hop)
    if len(env) < 4:
        return x
    peak = int(np.argmax(env))
    noise = float(np.median(env[:peak])) if peak > 4 else float(np.min(env))
    threshold = max(noise + 6.0, env[peak] - 40.0)
    i = peak
    while i > 0 and env[i - 1] > threshold:
        i -= 1
    return x[max(0, i * hop - int(0.002 * RATE)):]


# ---------------------------------------------------------------- analysis
@dataclass
class NoteStats:
    name: str
    midi: int
    f0: float = math.nan
    cents: float = math.nan
    inharmonicity: float = math.nan
    partials_fitted: int = 0
    levels: list = field(default_factory=list)       # dB re k=1 at 50 ms, k=1..12
    decays: list = field(default_factory=list)       # dB/s per partial (negative = falling)
    early_decay: float = math.nan                    # dB/s, summed partials, 0.05-0.8 s
    late_decay: float = math.nan                     # dB/s, summed partials, 1.5 s on
    t60: float = math.nan
    centroid_20ms: float = math.nan
    centroid_200ms: float = math.nan
    centroid_1s: float = math.nan
    attack_ms: float = math.nan


def estimate_f0(x: np.ndarray, guess: float, span: float = 1.12) -> float:
    """Autocorrelation pitch within guess/span .. guess*span."""
    seg = x[int(0.1 * RATE): int(0.6 * RATE)]
    if len(seg) < 2048:
        seg = x[: int(0.5 * RATE)]
    seg = seg - np.mean(seg)
    lo, hi = int(RATE / (guess * span)), int(RATE / (guess / span))
    spec = np.fft.rfft(seg, n=2 * len(seg))
    ac = np.fft.irfft(np.abs(spec) ** 2)[: hi + 2]
    lo = max(2, lo)
    if hi + 1 >= len(ac) or hi <= lo:
        return math.nan
    lag = lo + int(np.argmax(ac[lo:hi + 1]))
    a, b, c = ac[lag - 1], ac[lag], ac[lag + 1]
    shift = 0.5 * (a - c) / (a - 2 * b + c) if (a - 2 * b + c) != 0 else 0.0
    f0 = RATE / (lag + float(np.clip(shift, -1.0, 1.0)))
    return f0 if math.isfinite(f0) and f0 > 0 else math.nan


def peak_near(mag: np.ndarray, freq: float, size: int, width_hz: float):
    """(frequency, magnitude) of the largest bin within +-width_hz of freq."""
    lo = max(1, int((freq - width_hz) * size / RATE))
    hi = min(len(mag) - 2, int((freq + width_hz) * size / RATE) + 1)
    if hi <= lo:
        return freq, 0.0
    k = lo + int(np.argmax(mag[lo:hi + 1]))
    a, b, c = np.log(mag[k - 1] + 1e-20), np.log(mag[k] + 1e-20), np.log(mag[k + 1] + 1e-20)
    shift = 0.5 * (a - c) / (a - 2 * b + c) if (a - 2 * b + c) != 0 else 0.0
    return (k + shift) * RATE / size, mag[k]


def fit_inharmonicity(x: np.ndarray, f1: float):
    """Fit F and B from the partials of 0.1-0.6 s. Returns (F, B, partials used)."""
    seg = x[int(0.1 * RATE): int(0.6 * RATE)]
    size = max(1 << 15, 1 << int(math.ceil(math.log2(len(seg)))))
    mag = np.abs(np.fft.rfft(np.pad(seg * np.hanning(len(seg)), (0, size - len(seg)))))
    floor = np.median(mag) + 1e-20
    F, B = f1, 0.0
    found: list[tuple[int, float]] = []
    for k in range(1, FIT_PARTIALS + 1):
        predicted = k * F * math.sqrt(1 + B * k * k)
        if predicted > MAX_PARTIAL_HZ:
            break
        f, m = peak_near(mag, predicted, size, 0.2 * F)
        if m < 30 * floor:             # ~30 dB above the spectrum's median
            continue
        found.append((k, f))
        if len(found) >= 3:
            ks = np.array([p[0] for p in found], float)
            fs = np.array([p[1] for p in found])
            slope, intercept = np.polyfit(ks ** 2, (fs / ks) ** 2, 1)
            if intercept > 0:
                F, B = math.sqrt(intercept), max(0.0, slope / intercept)
    if len(found) < 4:
        return f1, math.nan, len(found)
    return F, B, len(found)


def analyse(name: str, midi: int, x: np.ndarray, seconds: float) -> NoteStats:
    st = NoteStats(name, midi)
    x = trim_to_onset(x)[: int(seconds * RATE)]
    if len(x) < int(1.0 * RATE):
        x = np.pad(x, (0, int(1.0 * RATE) - len(x)))
    guess = midi_to_hz(midi)
    f1 = estimate_f0(x, guess)
    if math.isnan(f1):
        print(f"  {name}: no clear pitch, using the nominal one")
        f1 = guess
    else:
        st.cents = 1200 * math.log2(f1 / guess)
    st.f0 = f1

    F, B, used = fit_inharmonicity(x, f1)
    st.inharmonicity, st.partials_fitted = B, used
    b = 0.0 if math.isnan(B) else B
    partials = [k * F * math.sqrt(1 + b * k * k) for k in range(1, HARMONICS + 1)]
    valid = np.array([p < MAX_PARTIAL_HZ for p in partials])

    # partial tracks: >= 4 periods per frame, centred on exact times (zeros before the onset)
    size = 1 << int(math.ceil(math.log2(max(2048, 4 * RATE / F))))
    hop = 480                                                   # 10 ms
    padded = np.concatenate([np.zeros(size // 2), x])
    window = np.hanning(size)
    times, tracks, centroids = [], [], []
    for start in range(0, len(x) - size // 2, hop):
        seg = padded[start: start + size]
        if len(seg) < size:
            break
        mag = np.abs(np.fft.rfft(seg * window))
        amps = np.array([peak_near(mag, f, size, 0.15 * F)[1] if ok else 0.0
                         for f, ok in zip(partials, valid)])
        times.append(start / RATE)
        tracks.append(20 * np.log10(amps + 1e-12))
        power = amps ** 2
        centroids.append(float(np.sum(np.arange(1, HARMONICS + 1) * power) / (np.sum(power) + 1e-30)))
    times, tracks = np.array(times), np.array(tracks)

    i50 = int(np.argmin(np.abs(times - 0.05)))
    st.levels = [float(v - tracks[i50, 0]) if ok else math.nan for v, ok in zip(tracks[i50], valid)]
    for k in range(HARMONICS):
        if not valid[k]:
            st.decays.append(math.nan)
            continue
        floor = np.percentile(tracks[:, k], 5)
        sel = (times > 0.1) & (times < 2.0) & (tracks[:, k] > floor + 10)
        if tracks[int(np.argmin(np.abs(times - 0.1))), k] < floor + 20:
            sel[:] = False                    # too weak to measure a decay
        st.decays.append(float(np.polyfit(times[sel], tracks[sel, k], 1)[0])
                         if np.count_nonzero(sel) >= 8 else math.nan)

    # two-stage decay of the summed partial energy
    total = 10 * np.log10(np.sum(10 ** (tracks[:, valid] / 10), axis=1) + 1e-30)
    floor = np.percentile(total, 3)
    above = total > floor + 8
    early = (times >= 0.05) & (times <= 0.8) & above
    late = (times >= 1.5) & above
    if np.count_nonzero(early) >= 10:
        st.early_decay = float(np.polyfit(times[early], total[early], 1)[0])
    if np.count_nonzero(late) >= 50:                     # at least 0.5 s of late tail
        st.late_decay = float(np.polyfit(times[late], total[late], 1)[0])

    def centroid_at(t: float) -> float:
        return centroids[int(np.argmin(np.abs(times - t)))]
    st.centroid_20ms = centroid_at(0.02)
    st.centroid_200ms = centroid_at(0.2)
    st.centroid_1s = centroid_at(1.0)

    # attack: running RMS one period long, sampled every 0.5 ms
    period = max(24, int(RATE / F))
    power = np.convolve(x[: int(0.3 * RATE)] ** 2, np.ones(period) / period, mode="same")
    lin = np.sqrt(power[::24])
    if np.max(lin) > 0:
        lin = lin / np.max(lin)
        st.attack_ms = float(max(0, int(np.argmax(lin > 0.9)) - int(np.argmax(lin > 0.1))) * 0.5)

    # T60 of the summed partial energy (hiss, rumble and room noise between the
    # partials don't count), smoothed over frames of >= 20 ms and two periods,
    # from the -5 to the -35 dB point; if it never falls 35 dB above the floor,
    # extrapolated from the slope of what is above the floor.
    smooth = max(2, int(math.ceil(max(0.02, 2 / F) / (hop / RATE))))
    env = 10 * np.log10(np.convolve(10 ** (total / 10), np.ones(smooth) / smooth, mode="valid") + 1e-30)
    t_env = times[: len(env)] + 0.5 * (smooth - 1) * hop / RATE
    top_i = int(np.argmax(env))
    after = env[top_i:] - env[top_i]
    usable = after > (floor + 8) - env[top_i]
    i5 = int(np.argmax(after < -5))
    i35 = int(np.argmax(after < -35))
    if i5 > 0 and i35 > i5 and usable[i35 - 1]:
        st.t60 = float((t_env[top_i + i35] - t_env[top_i + i5]) * 60 / 30)
    elif i5 > 0:
        sel = np.arange(len(after)) >= i5
        sel &= usable
        if np.count_nonzero(sel) > 10:
            slope = np.polyfit(t_env[top_i:][sel], after[sel], 1)[0]
            if slope < 0:
                st.t60 = float(-60 / slope)
    return st


# ---------------------------------------------------------------- import
def write_note(dst: Path, name: str, x: np.ndarray, max_seconds: float = 15.0) -> None:
    save(dst / f"{name}.wav", trim_to_onset(x)[: int(max_seconds * RATE)])


def import_iowa(src: Path, dst: Path) -> None:
    """Piano.mf.C4.aiff -> mf_60.wav (Iowa names middle C as C4)."""
    dst.mkdir(parents=True, exist_ok=True)
    made = 0
    for path in sorted(src.glob("Piano.*.aiff")):
        m = re.fullmatch(r"Piano\.(pp|mf|ff)\.([A-G]b?\d)", path.stem)
        if not m:
            print("skip (name)", path.name)
            continue
        midi = parse_note(m.group(2))
        if not LOWEST <= midi <= HIGHEST:
            continue
        x = load(path)
        f0 = estimate_f0(trim_to_onset(x), midi_to_hz(midi), 1.04)
        if math.isnan(f0) or abs(1200 * math.log2(f0 / midi_to_hz(midi))) > 60:
            print(f"  {path.name}: pitch {f0:.1f} Hz is not MIDI {midi}; skipped")
            continue
        write_note(dst, f"{m.group(1)}_{midi}", x)
        made += 1
    print(f"wrote {made} notes to {dst}")


def import_steinhoff(src: Path, dst: Path) -> None:
    """<id>__tedagame__c4.ogg -> mf_60.wav or mf_61.wav, by measured pitch."""
    dst.mkdir(parents=True, exist_ok=True)
    made, seen = 0, {}
    for path in sorted(src.glob("*__tedagame__*.ogg")):
        label = path.stem.split("__")[-1]
        try:
            named = parse_note(label)
        except (ValueError, KeyError):
            print("skip (name)", path.name)
            continue
        if not LOWEST - 1 <= named <= HIGHEST:
            continue
        x = load(path)
        f0 = estimate_f0(trim_to_onset(x), midi_to_hz(named + 0.5), 1.08)
        if math.isnan(f0):
            print(f"  {path.name}: no pitch; skipped")
            continue
        midi = hz_to_midi(f0)
        if midi not in (named, named + 1) or not LOWEST <= midi <= HIGHEST:
            print(f"  {path.name}: pitch {f0:.1f} Hz (MIDI {midi}) does not fit '{label}'; skipped")
            continue
        if midi in seen:
            print(f"  {path.name}: MIDI {midi} already from {seen[midi]}; skipped")
            continue
        seen[midi] = path.name
        write_note(dst, f"mf_{midi}", x)
        made += 1
    print(f"wrote {made} notes to {dst}")


# ---------------------------------------------------------------- compare
def find_renderer() -> Path:
    root = Path(__file__).resolve().parent.parent
    for p in sorted(root.glob("build/**/FakePianoRender")):
        if p.is_file() and "universal" not in str(p) and ".app" not in str(p):
            return p
    sys.exit("FakePianoRender not found: build it first")


def fmt(v, digits: int = 1) -> str:
    return "-" if v is None or (isinstance(v, float) and math.isnan(v)) else f"{v:.{digits}f}"


def median(values) -> float:
    v = [x for x in values if x is not None and not math.isnan(x)]
    return float(np.median(v)) if v else math.nan


def compare(notes_dir: Path, out: Path, realism: float, seconds: float, label: str) -> None:
    out.mkdir(parents=True, exist_ok=True)
    pattern = re.compile(r"(pp|p|mf|f|ff)_(\d+)")
    items = [(p, pattern.fullmatch(p.stem)) for p in sorted(notes_dir.glob("*.wav"))]
    items = [(p, m) for p, m in items if m and LOWEST <= int(m.group(2)) <= HIGHEST]
    if not items:
        sys.exit(f"no notes like mf_60.wav in {notes_dir}")

    render_dir = out / "fake"
    if render_dir.exists():
        shutil.rmtree(render_dir)
    render_dir.mkdir()
    listing = out / "notes.txt"
    listing.write_text("".join(f"{p.stem} {m.group(2)} {VELOCITY[m.group(1)]} {seconds + 0.1}\n"
                               for p, m in items))
    subprocess.run([str(find_renderer()), "--notes", str(listing), str(render_dir), str(realism)], check=True)

    rows = []
    for p, m in items:
        midi = int(m.group(2))
        ref = analyse(p.stem, midi, load(p), seconds)
        fake = analyse(p.stem, midi, load(render_dir / f"{p.stem}.wav"), seconds)
        rows.append((m.group(1), midi, ref, fake))
    (out / "stats.json").write_text(json.dumps(
        [{"dyn": d, "midi": n, "ref": asdict(r), "fake": asdict(f)} for d, n, r, f in rows],
        indent=1, default=lambda v: None).replace("NaN", "null"))
    write_report(rows, out, realism, seconds, label)
    plot(rows, out, label)
    print(f"wrote {out / 'report.md'}")


def pair(sel, fn):
    return median(fn(r) for r, _ in sel), median(fn(f) for _, f in sel)


def at(values, k):
    return values[k] if len(values) > k else math.nan


def write_report(rows, out: Path, realism, seconds, label) -> None:
    ref_name = label or "reference"
    lines = [f"# FakePiano vs {ref_name}\n",
             f"Realism {realism}. {len(rows)} notes, first {seconds:g} s of each. "
             "Each cell is reference / FakePiano (medians). Decay rates in dB/s (negative = falling); "
             "levels in dB relative to the fundamental at 50 ms; brightness is the partial centroid "
             "(partial number, k = 1..12); B is inharmonicity ×1e-4.\n"]

    def table(title, header, groups):
        lines.extend([f"\n## {title}\n", "| " + " | ".join(header) + " |",
                      "|" + "---|" * len(header)])
        for name, sel in groups:
            if not sel:
                continue
            cells = [name, str(len(sel))]
            for fn, digits in METRICS[title]:
                r, f = pair(sel, fn)
                cells.append(f"{fmt(r, digits)} / {fmt(f, digits)}")
            lines.append("| " + " | ".join(cells) + " |")

    by_register = [(name, [(r, f) for d, n, r, f in rows if lo <= n <= hi]) for lo, hi, name in REGISTERS]
    by_register.append(("all", [(r, f) for d, n, r, f in rows]))
    by_dyn = [(d, [(r, f) for dd, n, r, f in rows if dd == d]) for d in DYNAMICS]

    table("Decay by register",
          ["register", "notes", "T60 s", "k1 dB/s", "k6 dB/s", "k12 dB/s", "early dB/s", "late dB/s",
           "B ×1e-4", "partials fitted"], by_register)
    table("Spectrum by dynamic",
          ["dynamic", "notes", "k2 dB", "k4 dB", "k8 dB", "k12 dB", "brightness 20 ms", "200 ms", "1 s",
           "attack ms"], by_dyn)

    lines += ["\n## Every note\n",
              "| note | tune ¢ | T60 s | k1 dB/s | early dB/s | late dB/s | B ×1e-4 | brightness 20 ms |",
              "|---|---|---|---|---|---|---|---|"]
    for d, n, r, f in sorted(rows, key=lambda t: (t[1], DYNAMICS.index(t[0]))):
        cell = lambda fn, digits=1: f"{fmt(fn(r), digits)} / {fmt(fn(f), digits)}"
        lines.append(f"| {r.name} | {cell(lambda a: a.cents)} | {cell(lambda a: a.t60)} "
                     f"| {cell(lambda a: at(a.decays, 0))} | {cell(lambda a: a.early_decay)} "
                     f"| {cell(lambda a: a.late_decay)} | {cell(lambda a: a.inharmonicity * 1e4, 2)} "
                     f"| {cell(lambda a: a.centroid_20ms, 2)} |")
    (out / "report.md").write_text("\n".join(lines) + "\n")


METRICS = {
    "Decay by register": [
        (lambda a: a.t60, 1), (lambda a: at(a.decays, 0), 1), (lambda a: at(a.decays, 5), 1),
        (lambda a: at(a.decays, 11), 1), (lambda a: a.early_decay, 1), (lambda a: a.late_decay, 1),
        (lambda a: a.inharmonicity * 1e4, 2), (lambda a: float(a.partials_fitted), 0)],
    "Spectrum by dynamic": [
        (lambda a: at(a.levels, 1), 1), (lambda a: at(a.levels, 3), 1), (lambda a: at(a.levels, 7), 1),
        (lambda a: at(a.levels, 11), 1), (lambda a: a.centroid_20ms, 2), (lambda a: a.centroid_200ms, 2),
        (lambda a: a.centroid_1s, 2), (lambda a: a.attack_ms, 1)],
}


def plot(rows, out: Path, label: str) -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    ink, accent = "#1d1d1b", "#c0562f"
    markers = {"pp": "v", "p": "<", "mf": "o", "f": ">", "ff": "^"}
    fig, axes = plt.subplots(2, 3, figsize=(13.5, 7.5))
    scatter = ((axes[0, 0], lambda a: a.t60, "T60 (s)", True),
               (axes[0, 1], lambda a: a.inharmonicity, "inharmonicity B", True),
               (axes[0, 2], lambda a: a.centroid_20ms, "brightness at 20 ms (partial centroid)", False),
               (axes[1, 2], lambda a: a.early_decay - a.late_decay, "two-stage decay: early − late (dB/s)", False))
    for ax, fn, title, log in scatter:
        for dyn in DYNAMICS:
            sel = [(n, fn(r), fn(f)) for d, n, r, f in rows if d == dyn]
            if not sel:
                continue
            n, rv, fv = zip(*sel)
            ax.scatter(n, rv, color=ink, marker=markers[dyn], s=14, label=f"{label or 'reference'} {dyn}")
            ax.scatter(n, fv, color=accent, marker=markers[dyn], s=14, label=f"FakePiano {dyn}")
        if log:
            ax.set_yscale("log")
        ax.set_title(title, fontsize=10)
        ax.set_xlabel("MIDI note")
    axes[0, 0].legend(fontsize=7, ncol=2)

    mf = [(r, f) for d, n, r, f in rows if d == "mf"] or [(r, f) for d, n, r, f in rows]
    ks = np.arange(1, HARMONICS + 1)
    for ax, attr, title in ((axes[1, 0], "levels", "partial levels at 50 ms (dB re k=1), median mf"),
                            (axes[1, 1], "decays", "partial decay (dB/s), median mf")):
        ref = [median(at(getattr(r, attr), k) for r, _ in mf) for k in range(HARMONICS)]
        fake = [median(at(getattr(f, attr), k) for _, f in mf) for k in range(HARMONICS)]
        ax.plot(ks, ref, "-o", color=ink, label=label or "reference")
        ax.plot(ks, fake, "-o", color=accent, label="FakePiano")
        ax.set_title(title, fontsize=10)
        ax.set_xlabel("partial")
        ax.legend(fontsize=8)
    fig.suptitle(f"FakePiano vs {label or 'reference'}", fontsize=11)
    fig.tight_layout()
    fig.savefig(out / "compare.png", dpi=110)
    fig.savefig(out / "compare.jpg", dpi=60, pil_kwargs={"quality": 70})


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("iowa", "steinhoff"):
        a = sub.add_parser(name)
        a.add_argument("src", type=Path)
        a.add_argument("dst", type=Path)
    c = sub.add_parser("compare")
    c.add_argument("notes", type=Path)
    c.add_argument("out", type=Path)
    c.add_argument("--realism", type=float, default=0.5)
    c.add_argument("--seconds", type=float, default=8.0, help="analysis length for both (default 8)")
    c.add_argument("--label", default="", help="name of the reference set in the report")
    args = ap.parse_args()
    if args.cmd == "iowa":
        import_iowa(args.src, args.dst)
    elif args.cmd == "steinhoff":
        import_steinhoff(args.src, args.dst)
    else:
        compare(args.notes, args.out, args.realism, args.seconds, args.label)


if __name__ == "__main__":
    main()
