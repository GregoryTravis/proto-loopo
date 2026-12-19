# Start-offset test (run by ctest via GoldenCases.cmake).
#
# Renders the same scenario starting at several beats and checks that the
# parts that overlap are identical once lined up. Starting early, late, or in
# negative host time must not change what plays at a given beat.
#
# Inputs: RENDER, COMPARE, FIXTURES, OUTDIR, NAME, STARTS (|-joined beats,
# first one is the reference and must be the earliest), SAMPLES_PER_BEAT
# (constant over the start region), ARGS (|-joined, @F@ = FIXTURES).

string(REPLACE "|" ";" starts "${STARTS}")
string(REPLACE "@F@" "${FIXTURES}" args "${ARGS}")
string(REPLACE "|" ";" args "${args}")

list(GET starts 0 reference_start)
set(reference "")

foreach(start IN LISTS starts)
    set(out "${OUTDIR}/${NAME}-start${start}.wav")
    execute_process(COMMAND "${RENDER}" ${args} --start-beat ${start} --out "${out}"
                    RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "render from beat ${start} failed:\n${log}")
    endif()

    if(reference STREQUAL "")
        set(reference "${out}")
        continue()
    endif()

    # Beat `start` is this many samples into the reference render.
    math(EXPR skip "(${start} - (${reference_start})) * ${SAMPLES_PER_BEAT}")
    execute_process(COMMAND "${COMPARE}" "${reference}" "${out}" --skip-a ${skip}
                    RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
    message("start ${start} vs ${reference_start} (skip ${skip}):\n${log}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "render from beat ${start} differs from render from beat ${reference_start}")
    endif()
endforeach()
