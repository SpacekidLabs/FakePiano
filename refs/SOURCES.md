# Reference recordings (for measuring only)

These recordings are used only to measure real pianos (decay, inharmonicity,
hammer brightness, soundboard, sympathetic ring) and compare FakePiano against
them. They are never shipped in the plugin, a sample pack or the repository:
everything in `refs/` except this file is git-ignored. See FakePiano#10.

| Folder | Source | Instrument and contents | Terms | Downloaded |
|---|---|---|---|---|
| `iowa-piano/` | University of Iowa Electronic Music Studios, Musical Instrument Samples: https://theremin.music.uiowa.edu/MISpiano.html | Steinway & Sons model B **grand** (not upright, no felt), Neumann KM 84 8" above the strings. Single notes MIDI 36–96 at pp / mf / ff (183 files), 16-bit 44.1 kHz stereo AIFF | No formal licence; "freely available recordings" used in many research papers. Measure only, do not redistribute | 2026-12-04 |
| `steinhoff-upright/` | Freesound pack "88 piano keys, long reverb" by TEDAgame: https://freesound.org/people/TEDAgame/packs/25405/ | Old (60+ years) Steinhoff **upright**, top open, condenser mic near the treble end, sustain pedal down, one dynamic, OGG (lossy) | CC0 (public domain) | 2026-12-04 (88 OGG + licence file) |

Still wanted: Kawai Felt Piano (Jon Meyer Music, felt on the strings, 3 velocity
layers; needs an email signup). Not available anywhere with usable terms (record
our own): felt down vs up on the same upright, damper/release and key-up noise,
pedal noise.
