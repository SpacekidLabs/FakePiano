# Technical design

## Product contract

The instrument must read immediately as a dry, close, soft felt upright. It may
sound subtly procedural under close inspection; it does not need to pass as a
recording. High velocities become louder and texturally richer but never turn
into a bright concert grand. The reference aesthetic is Felt Instruments'
Lekko, not its sample implementation.

Version 0.6.0 seeks its acoustic identity through dispersive waveguide strings,
state-dependent nonlinear hammer contact, passive unison interaction, causal
string/soundboard feedback, unequal damping, one-way sympathetic resonance,
and soundboard-dominant radiation. A broad second-harmonic correction keeps an
exposed H2 from making the sustain read as an electric piano. These are compact
perceptual and physical approximations, not a complete mechanical simulation.
Perceptual success still requires audition; the architecture alone does not
establish it.

Version 0.6.0 targets:

- universal (arm64 and x86_64) VST3 and CLAP instruments on macOS;
- Ableton Live 12 as the first host;
- MIDI 36-96, labelled C1-C6 by Ableton;
- 32 persistent sounding keys at 48 kHz / 128 samples on a base M1;
- a canonical preset at 50% Realism with dry player-perspective stereo; the
  room exists only above 50% Realism;
- on/off sustain, sample-accurate note events, and additive re-strikes;
- deterministic per-key personality with audible but bounded per-strike
  differences; the canonical Imperfection value is 55%.

The engine contains no sample player, recorded audio, white-noise excitation
layer, impulse response, or convolution. The only room is a procedural
feedback delay network that Realism fades in above its midpoint.

## Signal path

```text
MIDI strike --> seeded force / hardness / lateral / unison conditions
                                    |
previous string observation --> nonlinear hysteretic hammer contact
                                    |
                                    +--> two-pole felt smoothing
                                    +--> fractional delayed-opposite force comb
                                             |
                                             v
                                  2- or 3-string waveguide unison
                                  delay + tuning + dispersion + loss
                                             |
                                  passive common/differential bridge mix
                                             |
                                  bridge force and tension proxy
                                    |                         |
                                    |                         +--> 2 bass/tenor
                                    |                              longitudinal modes
                                    |
                                    +--> quiet direct radiation
                                    +--> hybrid bridge map --> 72 soundboard modes
                                                                |            |
                                                       dry stereo velocity    |
                                                                             |
                                      one-sample reciprocal modal-velocity <--+
                                      return through the same bridge map

main bridge force --> damper-gated, one-way 6-partial/key sympathetic bank
                  --> same hybrid soundboard drive

key motion/release --> staggered string damping + deterministic modal impacts
```

## Persistent keys and waveguide strings

Each supported MIDI key owns its resonator state. A note-on injects energy into
the state already present instead of allocating and clearing a conventional
voice. Rapid repetitions therefore depend on timing and remaining loop phase.
Two hammer-contact slots allow a new contact while an earlier one is finishing.
A 32-key active-set limit steals the quietest released key first.

MIDI 36-42 use two primary waveguide strings; MIDI 43-96 use three. Each is a
folded digital waveguide with this round-trip topology:

```text
integer delay
  -> fractional-delay tuning allpass
  -> zero to six first-order dispersion allpasses, or (below 160 Hz)
     four fitted second-order dispersion allpasses
  -> folded-nut sign inversion
  -> passive unison mixer
  -> one-pole frequency-dependent loss and sub-unity loop gain
  -> negative bridge reflection + hammer force + returned soundboard wave
```

The circular delay is constrained to 2-4095 samples. A preparatory stiff-string
table uses

```text
f(p) = p f0 sqrt(1 + B p^2)
```

with register-dependent `B`, deterministic per-key tuning, decay, and
inharmonicity. `B` is 1.4e-4 through the wound bass and rises 7.5 % per
semitone above C3 (about 5e-4 near F4, 1.3e-3 near F5, 3e-3 near C7), as
measured on a Steinhoff upright and the Iowa Steinway B with
`Tools/refcompare.py` (FakePiano#10). The first sixteen available target
partials guide the audible waveguide fit; they are not separately rendered
oscillators. Integer delay, fractional tuning, and a shared dispersion
coefficient are searched together: the coefficient in a coarse and then a fine
pass, the integer delay only over the few values the phase budget at f0 allows
(this search also runs at note-on after Imperfection moves). The fundamental
receives the strongest phase-error weight; the other targets share equal weight.

Six dispersion sections are used for periods of 40-300 samples, four from 20,
two from 10 (and in loops of 300 samples or more that the bass design below
does not cover), one from 6, and none in loops too short for a useful section.

Strings below 160 Hz (MIDI 36-51) use four second-order allpass sections
instead, after Abel, Välimäki & Smith ("Robust, efficient design of allpass
filters for dispersive string sound synthesis", 2010). A stable allpass has
positive group delay and at most pi of phase per order, and a stiff bass
string needs about 6 x 2 pi of excess phase between f0 and its 34th partial
(about 2 pi per biquad, independent of f0, since the stretch depends on p
alone). Identical first-order sections spend that phase near Nyquist, so they
levelled off near the 25th partial (the bass measured B about 0.5e-4). The
biquads put their poles among the partials instead (about 2.3, 7.4, 13.3 and
20.9 f0 for B = 1.4e-4). The poles are fitted when the key's waveguides are
configured: B is read from the key's own modes (the highest partial in the
fundamental's unison family), then a few Levenberg-Marquardt steps on the four
pole angles and radii minimise the loop phase error of partials 2-34, with the
fundamental anchored and the start point a normalised fit for B = 1.4e-4. One
fit serves all strings of a key; the integer delay (whose search window grows
by the biquads' 60-125 samples of delay at f0) and tuning allpass then close
each string's fundamental exactly. Partials 1-20 land within a few cents of
`p f0 sqrt(1 + B p^2)`. The fit runs only when the fitted band lies below
0.4 fs (not at very low sample rates, which keep the first-order rule). The
bass now measures B 1.2-1.5e-4 at C2-C3 against 1.1-1.5e-4 on the Iowa
Steinway (C2-B2 median 1.31e-4 against 1.26e-4); C#3-D#3 follow the model's
rise above C3 to 1.4-2.0e-4, and E3 up, still on first-order sections, measure
1.0-1.2e-4. The four biquads cost about 4 % in `FakePianoBenchmark`; the fit
makes reconfiguring a bass key cheaper than the old coefficient search.

Natural and damped loop loss each combine a scalar gain with a one-pole filter.
The natural fit anchors the fundamental and a frequency of max(3.5 kHz, 6 f0) on
the measured partial-decay curve

```text
T60(f) = 0.3 + 6.5 / (1 + (f / 2500 Hz)^2)  seconds
```

scaled by the key's and string's decay factors, so partials below about 1 kHz
lose 6-12 dB/s and only those above about 2.5 kHz fall quickly. One member of
each unison (the weak string) has its T60 multiplied by 5.5 in the bass falling
to 2.5 at the top, the others by 0.8: a fast "prompt" sound followed by a slow
aftersound, the piano's double decay (late slopes of about -3 to -6 dB/s).

Changing Imperfection while a key rings does not rebuild that active loop.
Integer delay and allpass topology are latched until the key is clear, avoiding
a phase splice that could inject energy. The currently audible waveguide pitch
is fixed for the life of a ringing note; modal pitch settling is not part of
the v0.6 primary-string output.

For string arrivals `u_i`, the passive unison stage computes a weighted mean
`m` and applies

```text
u'_i = u_i + c (m - u_i)
```

where `c` ranges from `2e-6` to `8e-6` with Imperfection. The weighted common
mode is unchanged while differential modes are contracted. Combined with
unit-magnitude delay/allpass propagation and sub-unity loop loss, this cannot
create unison energy. It is deliberately weak enough to preserve slow beating;
most audible inter-string exchange comes through the body return described
below.

On final key release, each string moves toward independently fitted damper gain
and loss targets through a 10 ms smoothing stage. Deterministic damper arrival
is staggered over 0-4.5 ms. Sustain holds the natural-loss targets until pedal
release. Primary strings in the top register still follow note-off damping;
only the separate sympathetic bank treats MIDI 89 and above as undamped.

## Hammer contact and expression

Velocity maps independently to perceptual level and texture. Felt and velocity
set a two-pole excitation cutoff relative to f0 that opens by up to about two
octaves from pp to ff, so a harder strike is brighter as in the references, while a signed hammer-position comb
places physically motivated spectral cancellations. Seeded per-strike values
alter force, hardness, lateral contact, and unison balance. Wider variation is
bounded, chosen causally at the strike, and never becomes free-running random
modulation.

Normal note-on excitation contains no noise burst, fixed beta pulse, or imposed
force envelope. A dimensionless hammer mass advances against a previous-sample,
weighted bridge-end string observation. Positive compression generates a
one-sided power-law felt force with an exponent from 2.20 to 3.00. Small
loading/unloading hysteresis changes the return path. That physical force is
bounded for safety, slows the hammer mass, and is returned to each active
waveguide.

A nominal 0.42-2.40 ms target, derived from Felt, velocity, register, and
deterministic hardness variation, calibrates hammer velocity and stiffness; it
does not prescribe the force contour. Contact normally ends when compression
has cleared and the hammer is receding. A longer bound of three nominal contact
periods plus the force-comb history is a safety timeout.

Before injection, force passes through two cascaded one-pole smoothers. Each
string receives the smoothed force minus a linearly interpolated delayed copy;
the delay is the hammer-position fraction of that string's period. This
feed-forward 512-sample history implements the strike-position comb without a
time-varying element in the waveguide feedback loop. Lateral and asymmetry
conditions redistribute force between unison members.

The key-bed knock scales with velocity texture to the power 2.5, so it no longer
masks a soft note's attack. Two level trims keep the voicing change from moving
loudness: up to -5.5 dB at ff for the extra upper partials, and up to +8 dB at
MIDI 36 (fading out by MIDI 52) for the weakly radiated bass fundamental.

Randomness never uses a clock or `std::random_device`. A fixed patch seed is
hashed with MIDI note and strike index, so equal parameters and event timing
render bit-identically while successive strikes can still differ.

## Soundboard drive, radiation, and reciprocal return

Waveguide bridge force is the difference between each incoming and reflected
wave. Per-key signed bridge weights combine the unison, after which normalized
one- and two-pole radiation paths are blended 60/40, with their low-pass at
3.5 f0 below MIDI 72 rising toward 4.4 f0 at the top (it was 1.1 f0, which
left upper partials 15-25 dB under both references). The same radiation shape
is used for the quiet direct signal and the body drive. The stereo output then
passes a second-order 140 Hz high-pass (Q 0.65) for the soundboard's weak
radiation of the lowest fundamentals: in both references a bass note's second
partial is louder than its first.

A broad peaking-EQ dip is centered at `2.05 f0` with Q 1.8. Its depth is -4 dB
through MIDI 72, then smooth-fades to 0 dB by MIDI 90. Separate filter state is
kept for direct radiation and soundboard drive; the soundboard return is
unfiltered (see below). This is a
voicing correction for the hollow H2 emphasis of a bare delay loop, not an
attempt to remove the acoustic second partial.

Each key drives both a bass/treble bridge map and an interpolated position
across four bridge regions. Every soundboard mode receives the same hybrid
mixture: 88% from the established bass/treble map and 12% from the four-region
map. The soundboard contains 48 irregular lower modes and 24 short modes from
roughly 2.2-9 kHz. Output is modal velocity, not displacement, and each mode
has separate signed left/right radiation shapes.

The board also has an explicit causal return path. What the strings feel is a
second, feedback-only copy of every board mode below 3.2 kHz: the same
frequency, decay and couplings, but driven by the *unfiltered* bridge force
(plus the same mechanical, contact, longitudinal and sympathetic drive) instead
of the radiation-voiced one. Its modal velocity is sent back through the same
signed bass/treble and regional coupling coefficients used on input, yielding
six return ports. Those ports are stored for one sample, interpolated at each
key's bridge position and injected into each string, unfiltered, through the
same per-string bridge weight. Bridge mobility is `0.0005`. Feedback
participation is full for board modes through 1.4 kHz and smooth-fades to zero
at 3.2 kHz; all 72 modes still contribute to stereo radiation.

Drive and return therefore share one coupling with no added phase, so the
bridge can only take energy from the strings. Until FakePiano#10 the return
used the radiated board and passed back through the key's radiation low-pass
and H2 dip; in the bass that low-pass sits at 1.1 f0, so drive plus return
lagged up to ~110 degrees at the fundamental and the "bridge" fed energy into
strings whose partials met a board mode (held G#2 and B2 grew without bound;
about fifteen other keys were sustained artificially). The feedback copy costs
about 1 % CPU. `testEveryHeldNoteDecays` guards every key at Realism 0.5 and 1.

This matched drive/return topology is a reciprocal modal-velocity soundboard
approximation. It supplies body-dependent decay and inter-string exchange
while retaining a one-sample causal boundary. It is not a measured bridge
impedance or a claim of exact energy calibration.

## Sympathetic and secondary strings

Every supported key owns a secondary bank with up to six inharmonic modal
partials; modes above 42% of sample rate are disabled. The main four-region
bridge signal excites a key's bank only while that key is held, the sustain
pedal is down, or its MIDI note is 89 or higher. Closing a damper removes drive
and moves the bank toward a short damped decay.

Secondary output is routed onward into the body but never returns to its own
input or to a primary string. This one-way topology is stable and inexpensive.
Small deterministic detuning grows above MIDI 72 for restrained
secondary-string or duplex-like color. The bank is a harmonically selective
sympathetic approximation, not a reciprocal network of every physical string.

## Longitudinal component

Squared transverse-velocity estimates from the active waveguides are summed,
high-pass filtered at 32 Hz, and bounded to form a tension-change proxy. That
nonlinear signal drives two short longitudinal resonators plus a small direct
term. The layer is strongest through MIDI 54 and fades to zero by MIDI 68. It
is mixed quietly into bridge excitation for subtle wound-string strain, not as
a clearly audible metallic oscillator or waveguide pitch modulation.

## Mechanics

Key-bed impact, key release, and damper contact each excite a deterministic
cluster of four short damped modes. Frequencies, losses, and signed gains are
chosen at event start from the fixed key and strike seed; sample-by-sample
output then comes from oscillator state, not newly generated noise. Mechanics
scales this optional intimate-detail layer. Hammer/string contact, staggered
damper timing, and tonal damping remain active at Mechanics zero.

## Stereo and output

The quiet direct bridge-force path uses equal-power player-perspective panning
from bass-left to treble-right. The soundboard uses its own signed stereo mode
shapes; Stereo width scales both mappings continuously to mono. Modal-velocity
body output dominates the final mix, keeping the result dry and structural
rather than reverberant.

A static output safety knee is inactive below approximately -0.9 dBFS and
bounds only pathological dense peaks. Normal notes and chords do not pass
through a compressor.

## Verification gates

The pure C++ core is shared by the plugin, deterministic WAV renderer, and
CTest executable. The renderer uses one event list for both audio execution and
MIDI export and rejects note-pair matching that would change the event count.
Automated gates cover:

- exact silence before MIDI, finite output, and reset/re-render determinism;
- monotonic velocity RMS, sustain/damper behavior, and overlapping note
  ownership;
- persistent energy across repeated strikes and deterministic but non-identical
  fresh strikes across Imperfection settings;
- waveguide fundamental accuracy without octave errors at low, normal, and
  high supported sample rates;
- a pitched string-driven onset with Mechanics at zero;
- causal, subordinate one-way sympathetic buildup;
- exact clearing of primary strings, sympathetic modes, longitudinal modes,
  soundboard, and DC state;
- mono-width collapse, supported sample rates, and the 32-key active cap;
- bounded extended full-pedal and maximum-Imperfection stress renders.

Listening across the supported range remains the final acoustic gate.
Automated checks protect behavior, tuning, determinism, and stability; they do
not establish that the result sounds convincingly like a felt upright.
