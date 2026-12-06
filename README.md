# FakePiano

FakePiano is a sample-free, procedural felt-upright instrument for macOS
(Apple Silicon and Intel). Version 0.6.0 synthesizes the hammer, strings, bridge,
soundboard, sympathetic response, and close mechanical detail in real time.
There is no sample player, recorded audio, white-noise excitation layer, or
convolution. At 50% Realism (the default) the sound is fully dry; above that, a
small procedural room fades in.

![FakePiano holding a C major chord](docs/fakepiano-editor.jpg)

The primary string model is now a set of persistent, coupled digital
waveguides. Each key owns two waveguide strings in MIDI 36-42 and three in MIDI
43-96. Every loop combines an integer delay, fractional-delay tuning allpass,
up to two dispersion allpasses, and a frequency-dependent loss filter. The
loop phase is fitted against stiff-string partial targets, so the overtones
stretch together rather than behaving like a perfectly harmonic oscillator.
Natural and damper losses are fitted separately.

The hammer is a causal, nonlinear contact model rather than a noise burst or a
precomputed attack envelope. A dimensionless hammer mass compresses hysteretic
felt against the previous-sample string observation; the resulting force feeds
the same waveguide strings. Two-pole felt smoothing and a fractionally delayed,
opposite force create the hammer-position comb without putting a time-varying
filter inside a string loop. The nominal 0.42-2.40 ms contact target calibrates
velocity and stiffness, while separation normally emerges from hammer/string
motion. A bounded timeout remains only as a safety guard.

Unison coupling is passive. At the bridge, each string arrival moves only a
tiny amount toward the weighted unison mean. The common mode is preserved and
the differential modes are contracted, allowing slow beating without an
energy-creating crossfeed. The soundboard provides the more audible exchange:
its low modal velocities return one sample later through the same signed bridge
map and per-string bridge weights used for excitation. This is an efficient
reciprocal approximation, not a calibrated bridge-impedance solver.

The 72-mode soundboard combines 48 irregular lower modes with 24 short
high-frequency modes. It is driven through an 88% bass/treble map plus a 12%
four-region bridge map and radiates modal velocity into dry stereo. A broad
H2 correction, centered near 2.05 times each key's fundamental, is applied to
the direct, body-drive, and returned-body paths to prevent the exposed second
harmonic from reading like an electric piano. The dip is strongest below MIDI
72 and fades away through the upper register.

A separate, stable one-way sympathetic bank follows the first six possible
partials of every supported key. It listens to the main bridge while that key
is held, the sustain pedal is down, or the note is in the undamped sympathetic
top register (MIDI 89 and above), then radiates through the same body. Two
short longitudinal resonances add restrained wound-string strain in the bass
and tenor. Key-bed, release, and damper details are deterministic clusters of
short modal impacts; they do not use generated noise.

The result remains deliberately soundboard-dominant, soft, dark, intimate,
dry, organic, and slightly uncanny. It is a compact perceptual/physical model,
not a claim of complete piano mechanics. Whether the voicing reads as
sufficiently acoustic remains a listening question rather than an automated
claim.

The first milestone covers MIDI notes 36 through 96 (Ableton Live 12's C1-C6),
uses simple sustain-pedal behavior, and targets 32 simultaneously sounding
keys on a base Apple Silicon M1 at 48 kHz with a 128-sample buffer. The plugin
targets universal (Apple Silicon and Intel) VST3, CLAP and AU instruments on macOS
11 or later and ships with fourteen factory presets spread along Realism; Felt
Upright (50%) is the canonical one.

## Build on macOS

Requirements:

- Apple Command Line Tools
- CMake 3.22 or newer
- Network access on the first configure: CMake fetches pinned versions of JUCE
  8.0.9 and clap-juce-extensions. A JUCE 8.0.9+ checkout next to this
  repository as `../JUCE`, or one supplied with
  `-DJUCE_DIR=/absolute/path/to/JUCE`, is used instead when present

```sh
/Applications/CMake.app/Contents/bin/cmake \
  -S . -B build -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DBUILD_TESTING=ON

/Applications/CMake.app/Contents/bin/cmake --build build --parallel
/Applications/CMake.app/Contents/bin/ctest --test-dir build --output-on-failure
```

The VST3, CLAP and AU bundles are written beneath
`build/FakePiano_artefacts/RelWithDebInfo/`. They are not installed
automatically.

To build the universal installer, run `scripts/make-pkg.sh`. It writes
`build/pkg/FakePiano-<version>-universal.pkg`, which installs only:

- `/Library/Audio/Plug-Ins/VST3/FakePiano.vst3`
- `/Library/Audio/Plug-Ins/CLAP/FakePiano.clap`
- `/Library/Audio/Plug-Ins/Components/FakePiano.component` (AU, for Logic Pro;
  passes `auval -v aumu FkPn OFLb`)

Windows test builds (VST3 + CLAP) come from CI: `.github/workflows/windows.yml`
builds them, checks the VST3 with pluginval and puts a zip on the
`windows-test` pre-release.

## Deterministic reference render

```sh
./build/FakePianoRender build/reference.wav
```

The renderer produces `build/reference.wav` and a matching
`build/reference.mid` containing a fixed velocity ladder, repeated-note
passage, chord, and sustain-pedal release. Both files come from the same event
list, and MIDI note-pair matching is checked without accepting inserted events.
The render exercises the same engine used by the plugin, and the MIDI file can
be dragged directly into Ableton Live 12.

## Current controls

- Realism (the big knob): 50% is the modelled piano exactly as before this
  control existed (checked bit-for-bit by the tests). Turning it down idealises
  the piano: unisons lock in tune, the effective Imperfection, mechanical
  noises, sympathetic and longitudinal response fade out, and a plain
  harmonic synthetic voice takes over, so 0% is a fully synthetic,
  e-piano/bell-like tone. Turning it up adds a fuller soundboard body, a
  harder and quicker hammer strike, more wound-string growl and longer
  sustain in the low register, louder mechanical detail and sympathetic
  resonance, and a small eight-line feedback-delay-network room (no impulse
  response). Changes to the hammer and bass sustain apply from the next strike.
- Felt: nominal hammer-contact calibration, nonlinear felt behavior, and the
  darkness of the two-pole string excitation
- Dynamics: velocity-to-level range; velocity continues to change hammer
  texture independently
- Mechanics: level of deterministic key-bed, release, and damper impacts; the
  coherent felt/string contact remains active at zero
- Imperfection: a subtle-to-extreme range for stable per-key tuning, decay and
  inharmonicity; per-strike force, hardness, lateral position and unison
  balance; passive unison mixing; mechanical variation; and damper timing. The
  canonical preset defaults to 55%
- Stereo: player-perspective keyboard and soundboard width
- Output: final level
- Felt Mute (the lever on the fallboard, or the middle pedal, CC 66): an
  upright's practice-pedal felt rail between the hammers and the strings.
  The hammer strikes through an extra layer of felt: a contact about 3x as
  long (a little thicker above 50 % Realism), softer and more hysteretic, so
  notes are about 13 dB quieter and much darker while the hammer thud and the
  key noise stay close. It is all in the contact model (no output filter).
  Switching it changes the next strikes only; ringing notes carry on. Off is
  bit-identical to the piano without it. Saved with presets; the factory
  presets Felt Rail and Muted Room have it on.

## Prepared piano

Objects between the strings, Cage-style, modelled in the string loops (no
samples, no output effect). Click **Prepare** in the top row to open the list;
drag on it to set how much of the list is on the strings (0 % is the
unprepared piano, bit-identical; that is every factory sound but the four
below).

![The preparation list](docs/fakepiano-preparations.jpg)

- **Bolt / screw:** a point mass. An allpass comb at the object's place bends
  every partial by its own amount (gong-like, inharmonic), and the bolt takes
  energy away, so the note rings about 2.5 s at full amount.
- **Rubber:** a lossy point damper. Partials with a node at the wedge pass;
  the others die in a few trips: a short, pitched thud.
- **Paper / foil:** a rattle. Past a gap the paper slaps the string, so only
  hard notes buzz; soft ones are untouched.

Each of the four rows takes an object, a key range (C1-C6), where it sits
(from near the bridge to the middle of the string) and an amount. A key takes
the first row that holds it; keys outside every row stay a normal piano. All
three are passive in the loop (a held note always dies away, tested), the CPU
cost is unchanged (32 keys, 0.50 ms per 128-sample block on an M1), and a
retuned key (MTS-ESP) keeps its object. A change reaches a key on its next note
from silence, so a ringing string never jumps. The list is saved with the
session and with your presets. Factory sounds: Gamelan Bolts, Rubber Drums,
Paper Buzz, Half Prepared.

## Microtonal tuning (MTS-ESP)

With an MTS-ESP master in the session (MTS-ESP Mini, a tuning plug-in, or a
DAW that is one), each key plays the master's pitch for its note and channel;
notes the master leaves out are skipped. A retuned key keeps the tone and decay
of its place on the keyboard: only its strings' pitch changes. Silent keys
follow a new tuning a couple per audio block, so a strike rarely has to
re-string its key itself. Without a master the piano is in equal temperament
as before. `FakePianoMtsCheck` (macOS) plays the real processor under a 31-EDO
master and checks the pitch.

The MTS-ESP client SDK by ODDSound is vendored unmodified in
`ThirdParty/mts-esp/` under its own permissive licence.

The project is released under the MIT License. See `LICENSE`.
