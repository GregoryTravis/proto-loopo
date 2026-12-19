# Golden-file tests: render a scenario with loopo2-render and compare it with
# Tests/golden/<name>.wav using loopo2-compare.
#
# To accept new output as the golden (after an intended change):
#   LOOPO2_UPDATE_GOLDEN=1 ctest -R golden
# A missing golden file is written on first run (and the test says so).
#
# Inputs come from `loopo2-render make-fixtures` (the make-fixtures test).
#
# Every render starts 4 beats before bar 1 (the render tool's default), so
# host time starts negative, as in a Logic count-in.
#
# Each scenario runs twice: with the plugin code built into the render tool,
# and through the real built AU (golden-<name>-au), which the render tool
# registers in its own process only, without installing it. Both must match
# the same golden file.

# 32-bit float output: loops are normalized to 0 dBFS, so mixes go over full
# scale, and fixed-point goldens would clip (hiding differences).
set(_common --sr 16000 --bits 32 --tail 0.5)

function(_loopo2_golden_test test_name out_name golden_name compare_only)
    # add_test would split a ;-list into separate arguments; pass it |-joined.
    string(JOIN "|" joined_args ${ARGN})
    add_test(NAME ${test_name}
        COMMAND ${CMAKE_COMMAND}
            -DRENDER=$<TARGET_FILE:loopo2-render>
            -DCOMPARE=$<TARGET_FILE:loopo2-compare>
            -DFIXTURES=${LOOPO2_FIXTURES_DIR}
            -DOUT=${LOOPO2_RENDER_DIR}/${out_name}.wav
            -DGOLDEN=${LOOPO2_GOLDEN_DIR}/${golden_name}.wav
            "-DARGS=${joined_args}"
            -DCOMPARE_ONLY=${compare_only}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/Tests/RunGolden.cmake)
    set_tests_properties(${test_name} PROPERTIES FIXTURES_REQUIRED loopo2_fixtures)
endfunction()

function(loopo2_golden name golden_name)
    # Only the first scenario using a golden may write it (basic-block64
    # shares basic's); variants only compare.
    if(name STREQUAL golden_name)
        set(compare_only OFF)
    else()
        set(compare_only ON)
    endif()
    _loopo2_golden_test(golden-${name} ${name} ${golden_name} ${compare_only} ${ARGN})
    _loopo2_golden_test(golden-${name}-au ${name}-au ${golden_name} ON --plugin au ${ARGN})
    set_tests_properties(golden-${name}-au PROPERTIES DEPENDS golden-${golden_name})
    if(compare_only)
        set_tests_properties(golden-${name} PROPERTIES DEPENDS golden-${golden_name})
    endif()
endfunction()

function(loopo2_offsets name)
    cmake_parse_arguments(O "" "SAMPLES_PER_BEAT" "STARTS;ARGS" ${ARGN})
    string(JOIN "|" joined_starts ${O_STARTS})
    string(JOIN "|" joined_args ${O_ARGS})
    add_test(NAME offsets-${name}
        COMMAND ${CMAKE_COMMAND}
            -DRENDER=$<TARGET_FILE:loopo2-render>
            -DCOMPARE=$<TARGET_FILE:loopo2-compare>
            -DFIXTURES=${LOOPO2_FIXTURES_DIR}
            -DOUTDIR=${LOOPO2_RENDER_DIR}
            -DNAME=${name}
            "-DSTARTS=${joined_starts}"
            -DSAMPLES_PER_BEAT=${O_SAMPLES_PER_BEAT}
            "-DARGS=${joined_args}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/Tests/RunOffsets.cmake)
    set_tests_properties(offsets-${name} PROPERTIES FIXTURES_REQUIRED loopo2_fixtures)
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

# A note already held while host time is negative (the v1 static bug).
loopo2_golden(count-in count-in
    --midi @F@/count-in.mid --hold C2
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

# The VST3 build too (one scenario; the AU covers all of them).
_loopo2_golden_test(golden-routing-speed-vst3 routing-speed-vst3 routing-speed ON
    --plugin vst3
    --midi @F@/routing.mid
    --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav
    --route D2=2 --speed D2=2x --global-speed 1/2x --buses 2 --seconds 2
    ${_common})
set_tests_properties(golden-routing-speed-vst3 PROPERTIES DEPENDS golden-routing-speed)

# Starting at -4 (count-in), 0, or +2 beats must not change what plays from
# beat 2 on. A tempo change at beat 8 is crossed by all three.
loopo2_offsets(start-offsets
    STARTS -4 0 2
    SAMPLES_PER_BEAT 8000
    ARGS --midi @F@/offsets.mid
         --loop C2=@F@/loop-a.wav --loop D2=@F@/loop-b.wav --loop E2=@F@/loop-c.wav
         ${_common})
