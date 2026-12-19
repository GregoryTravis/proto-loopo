# Golden-file tests: render a scenario with loopo2-render and compare it with
# Tests/golden/<name>.wav using loopo2-compare.
#
# To accept new output as the golden (after an intended change):
#   LOOPO2_UPDATE_GOLDEN=1 ctest -R golden
# A missing golden file is written on first run (and the test says so).
#
# Audio comes from the real loop banks in LOOPO2_BANKS_DIR (default
# ~/loopo-banks): every subdirectory with a loops/ folder is a bank. The banks
# are only read. The banks are listed when CMake configures, so re-run CMake
# (any ./build.sh) after adding one. If a bank's files change, its goldens
# no longer match; regenerate them.
#
# MIDI files come from `loopo2-render make-fixtures` (the make-fixtures test).
#
# Every render starts 4 beats before bar 1 (the render tool's default), so
# host time starts negative, as in a Logic count-in.
#
# Each golden runs twice: with the plugin code built into the render tool,
# and through the real built AU (golden-<name>-au), which the render tool
# registers in its own process only, without installing it. Both must match
# the same golden file.

set(LOOPO2_BANKS_DIR "$ENV{HOME}/loopo-banks" CACHE PATH "Loop banks for golden tests (each with a loops/ subdir)")
# The bank the scenario tests use.
set(LOOPO2_SCENARIO_BANK "clyde-stubblefield" CACHE STRING "Bank used by the golden scenarios")

# 32-bit float output: loops are normalized to 0 dBFS, so mixes go over full
# scale, and fixed-point goldens would clip (hiding differences).
# --require-audio: a silent render fails instead of becoming a golden.
set(_common --sr 16000 --bits 32 --tail 0.5 --require-audio)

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

# ---------------------------------------------------------------------------
# Find the banks.
set(_banks "")
if(IS_DIRECTORY "${LOOPO2_BANKS_DIR}")
    file(GLOB _candidates LIST_DIRECTORIES true "${LOOPO2_BANKS_DIR}/*")
    list(SORT _candidates)
    foreach(dir IN LISTS _candidates)
        if(IS_DIRECTORY "${dir}/loops")
            get_filename_component(bank "${dir}" NAME)
            list(APPEND _banks "${bank}")
        endif()
    endforeach()
endif()
list(LENGTH _banks _bank_count)
message(STATUS "Loopo2 golden tests: ${_bank_count} banks in ${LOOPO2_BANKS_DIR}")

# ---------------------------------------------------------------------------
# Scenarios, using the loops of one bank (sorted by name, from C2 up: C2 is
# the bank's first loop, D2 its third, E2 its fifth).
set(_scenario "${LOOPO2_BANKS_DIR}/${LOOPO2_SCENARIO_BANK}/loops")
if(IS_DIRECTORY "${_scenario}")
    set(_bank --loop-dir ${_scenario})

    # Three loops at a steady tempo, overlapping notes.
    loopo2_golden(basic basic --midi @F@/basic.mid ${_bank} ${_common})

    # Same scenario with tiny blocks: must match the same golden (block size
    # must not change the sound).
    loopo2_golden(basic-block64 basic --midi @F@/basic.mid ${_bank} ${_common} --block 64)

    # Tempo 120 -> 90 -> 150 while loops are held.
    loopo2_golden(tempo-change tempo-change --midi @F@/tempo-change.mid ${_bank} ${_common})

    # A note already held while host time is negative (the v1 static bug).
    loopo2_golden(count-in count-in --midi @F@/count-in.mid --hold C2 ${_bank} ${_common})

    # Per-loop routing and speeds: D2 on bus 2 at 2x, global 1/2x.
    loopo2_golden(routing-speed routing-speed
        --midi @F@/routing.mid ${_bank}
        --route D2=2 --speed D2=2x --global-speed 1/2x --buses 2 --seconds 5
        ${_common})

    # Transport stopped: held loop free-runs at the default tempo.
    loopo2_golden(stopped stopped --stopped --hold C2 ${_bank} --seconds 2 ${_common})

    # The VST3 build too (one scenario; the AU covers all of them).
    _loopo2_golden_test(golden-routing-speed-vst3 routing-speed-vst3 routing-speed ON
        --plugin vst3
        --midi @F@/routing.mid ${_bank}
        --route D2=2 --speed D2=2x --global-speed 1/2x --buses 2 --seconds 5
        ${_common})
    set_tests_properties(golden-routing-speed-vst3 PROPERTIES DEPENDS golden-routing-speed)

    # Starting at -4 (count-in), 0, or +2 beats must not change what plays
    # from beat 2 on. A tempo change at beat 8 is crossed by all three.
    loopo2_offsets(start-offsets
        STARTS -4 0 2
        SAMPLES_PER_BEAT 8000
        ARGS --midi @F@/offsets.mid ${_bank} ${_common})
else()
    message(WARNING "Loopo2: scenario bank ${_scenario} not found; scenario golden tests skipped")
endif()

# ---------------------------------------------------------------------------
# Every bank: a tour of its loops (tour.mid plays C2 upward, one per beat,
# three at a time, through tempo changes).
foreach(bank IN LISTS _banks)
    loopo2_golden(bank-${bank} bank-${bank}
        --midi @F@/tour.mid --loop-dir "${LOOPO2_BANKS_DIR}/${bank}/loops" ${_common})
endforeach()
