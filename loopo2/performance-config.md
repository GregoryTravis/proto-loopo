# Loopo2: building for real use

A checklist of build options to change when rebuilding Loopo2 to use for real
rather than for development and glitch hunting. Each item says what it costs
when left on.

- [ ] **Glitch log off.** In `Source/Plugin/Diagnostics.h` set
      `kDiagnosticsCompiledIn` to `false` (or build with
      `./build.sh --release --no-diagnostics`, which does the same without
      editing the file).
      When on, it costs:
      - the history buffer: 8192 blocks (about 1 MB) per instance, filled
        all the time so a log can include the minute before you press Log
      - one record written per audio block (no locks, no allocation), plus a
        scan of every output channel for its peak
      - a text event (under a lock, on non-audio threads) for each state
        save or load, loop change, prepare and so on
      - the Advanced panel's "Log to /tmp/loopo2-logs" switch
      The Advanced panel's readouts (load, position checks) stay either way.

- [ ] **Release build.** `./build.sh --release` (identity "Loopo2"; dev builds are
      "Loopo2Dev"). Both are optimized.

- [ ] **Version.** `VERSION` in `CMakeLists.txt` (0.2.0 during development; set it
      back to 0.1.0 or bump it for a release).

- [ ] **Check.** `--test` (the tests pass with the log switched off too) and
      `--install --auval` once Logic is closed.
