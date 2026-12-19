# Loopo2

Beat-synchronized loop sampler (AU / VST3 / Standalone) by MRT. A ground-up
rewrite of Loopo (v1, in `../Source`).

Every loop is always "playing" on a 4-beat bar locked to the host tempo; a
note-on fades it in at wherever it is in the bar, and note-off fades it out.
Loops of any length are resampled on the fly to fill the bar, through tempo
changes.

## Build

```bash
./build.sh            # Debug: plugin + tools + tests (never installs)
./build.sh --test     # ... and run the whole test suite
./build.sh --install --auval   # install, then Apple's AU validator (auval -strict)
./build.sh --release  # Release, in build-release/
./build.sh --install  # also copy Loopo2.component/.vst3 into ~/Library/Audio/Plug-Ins
./build.sh --xcode    # generate build-xcode/Loopo2.xcodeproj
```

Needs CMake ≥ 3.22, Ninja, and JUCE 8 at `~/JUCE` (override with
`-DJUCE_DIR=...`). Plugin bundles land in
`build/Loopo2_artefacts/<Config>/{AU,VST3,Standalone}/`.

Identity (distinct from v1, so both can be installed): AU `aumu Lop2 Mrtl`,
shown as "MRT: Loopo2", bundle ID `com.mrt.loopo2`.

## Command-line rendering and tests

`loopo2-render` runs MIDI through the plugin offline, with a fake host
transport driven by the MIDI file's tempo map, and writes a WAV:

```bash
R=build/loopo2-render_artefacts/Debug/loopo2-render
$R make-fixtures /tmp/fx                                   # test loops + MIDI files
$R --midi /tmp/fx/basic.mid --loop C2=/tmp/fx/loop-a.wav --loop D2=/tmp/fx/loop-b.wav --out out.wav
$R --loop-dir ~/loopo-banks/x/loops --midi song.mid --buses 16 --out all-buses.wav
$R --state my.loopo2 --start-beat 0 --hold C2 --out from-bar1.wav  # default start is beat -4
$R ... --plugin au                                   # through the real built AU (not installed)
$R ... --plugin vst3                                 # ... or the built VST3, or --plugin PATH
$R --loop-dir ... --snapshot-ui window.png                        # picture of the plugin window
$R --help
```

Renders start at beat -4 by default (one bar before bar 1), so host time
starts negative, as in a Logic count-in.

`--plugin au` loads this build's `Loopo2.component` and registers it inside
the render process only (a "fake install"): nothing is copied to
`~/Library`, and no other app sees it.

`loopo2-compare expected.wav actual.wav [--tolerance 1e-5] [--skip-a N] [--skip-b N]`
diffs two renders (the skips line up renders that started at different times).

`ctest` (in `build/`, or `./build.sh --test`) is the whole suite:

- `unit`: engine, state format (validation, fuzzing, migrations), processor,
  tempo map.
- `golden-<name>`: renders a scenario and compares it with
  `Tests/golden/<name>.wav`; `golden-<name>-au` renders it again through the
  real AU and must match the same file; `golden-routing-speed-vst3` does the
  same through the VST3.
- `offsets-start-offsets`: one scenario rendered from beats -4, 0 and +2; the
  overlapping parts must be identical.

`auval` isn't part of ctest: it only sees installed AUs (`./build.sh --install --auval`).

Goldens and test loops (`Tests/golden/`, `Tests/loops/`) are not committed
yet; a missing golden is written on the first run. After an intended change
in sound, regenerate them and listen:

```bash
cd build && LOOPO2_UPDATE_GOLDEN=1 ctest -R golden
```

## Layout

- `Source/Engine/` — real-time engine (no plugin or GUI code): loop samples,
  transport → beat tracking, voices, resampling.
- `Source/Plugin/` — the AudioProcessor, state format and versioning.
- `Source/UI/` — the editor (vertical keyboard, one row per note).
- `Tools/render/`, `Tools/compare/` — CLI tools.
- `Tests/` — unit tests, golden scenarios and golden WAVs.
