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
./build.sh --test     # ... and run all tests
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
$R --state my.loopo2 --start-beat -4 --hold C2 --out countin.wav   # count-in / negative time
$R ... --plugin build/Loopo2_artefacts/Debug/VST3/Loopo2.vst3      # through the real built plugin
$R --loop-dir ... --snapshot-ui window.png                        # picture of the plugin window
$R --help
```

`loopo2-compare expected.wav actual.wav [--tolerance 1e-5]` diffs two renders.

`ctest` (in `build/`) runs the unit tests and the golden tests: each golden
test renders a scenario and compares it with `Tests/golden/<name>.wav`. After
an intended change in sound, regenerate them and listen before committing:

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
