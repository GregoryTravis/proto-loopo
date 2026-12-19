# Golden-file tests: render a scenario with loopo2-render and compare it with
# Tests/golden/<name>.wav using loopo2-compare.
#
# To accept new output as the golden (after an intended change):
#   LOOPO2_UPDATE_GOLDEN=1 ctest -R golden
# A missing golden file is written on first run (and the test says so).
#
# Inputs come from `loopo2-render make-fixtures` (the make-fixtures test),
# so only the golden outputs are binary files in the repo.

set(_common --sr 16000 --bits 24 --tail 0.5)

function(loopo2_golden name golden_name)
    # add_test would split a ;-list into separate arguments; pass it |-joined.
    string(JOIN "|" joined_args ${ARGN})
    add_test(NAME golden-${name}
        COMMAND ${CMAKE_COMMAND}
            -DRENDER=$<TARGET_FILE:loopo2-render>
            -DCOMPARE=$<TARGET_FILE:loopo2-compare>
            -DFIXTURES=${LOOPO2_FIXTURES_DIR}
            -DOUT=${LOOPO2_RENDER_DIR}/${name}.wav
            -DGOLDEN=${LOOPO2_GOLDEN_DIR}/${golden_name}.wav
            "-DARGS=${joined_args}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/Tests/RunGolden.cmake)
    set_tests_properties(golden-${name} PROPERTIES FIXTURES_REQUIRED loopo2_fixtures)
endfunction()

# Three loops of different lengths/channels at a steady tempo, overlapping notes.
loopo2_golden(basic basic
    --midi @F@/basic.mid
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav --loop E2=@F@/loop-c.wav
    ${_common})

# Same scenario with tiny blocks: must match the same golden (block size must
# not change the sound).
loopo2_golden(basic-block64 basic
    --midi @F@/basic.mid
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav --loop E2=@F@/loop-c.wav
    ${_common} --block 64)

# Tempo 120 -> 90 -> 150 while loops are held.
loopo2_golden(tempo-change tempo-change
    --midi @F@/tempo-change.mid
    --loop C2=@F@/loop-a.wav --loop E2=@F@/loop-c.wav
    ${_common})

# Starts 4 beats before the project start with a note already held:
# negative host time (the v1 static bug).
loopo2_golden(count-in count-in
    --midi @F@/count-in.mid --start-beat -4 --hold C2
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav
    ${_common})

# Per-loop routing and speeds: D2 on bus 2 at 2x, global 1/2x.
loopo2_golden(routing-speed routing-speed
    --midi @F@/routing.mid
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav
    --route D2=2 --speed D2=2x --global-speed 1/2x --buses 2 --seconds 2
    ${_common})

# Transport stopped: held loop free-runs at the default tempo.
loopo2_golden(stopped stopped
    --stopped --hold C2 --loop C2=@F@/loop-c.wav --seconds 2
    ${_common})

# End to end: the same scenario through the real built VST3, loaded by the
# render tool's plugin host. Must match the built-in render exactly. (An AU
# can only be hosted once installed, so there's no AU variant here.)
loopo2_golden(routing-speed-vst3 routing-speed
    --plugin $<TARGET_BUNDLE_DIR:Loopo2_VST3>
    --midi @F@/routing.mid
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav
    --route D2=2 --speed D2=2x --global-speed 1/2x --buses 2 --seconds 2
    ${_common})
