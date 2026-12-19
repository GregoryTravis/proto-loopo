# v1-vs-v2 comparison test (see GoldenCases.cmake). Renders the same scenario
# through Loopo v1 (the installed SamplerPlugin AU, given the bank folder as
# its state) and through v2, and checks they're close.
#
# Inputs: RENDER, COMPARE, V1, ARCH (architecture to run the render tool as,
# matching the v1 binary), BANK, OUTDIR, NAME, LIMIT (dB relative),
# SKIP (samples to ignore at the start), ARGS (|-joined, @F@ = FIXTURES),
# V1_ARGS, V2_ARGS (|-joined, extra per side).

foreach(list ARGS V1_ARGS V2_ARGS)
    string(REPLACE "@F@" "${FIXTURES}" ${list} "${${list}}")
    string(REPLACE "|" ";" ${list} "${${list}}")
endforeach()
file(MAKE_DIRECTORY "${OUTDIR}")

set(v1_out "${OUTDIR}/${NAME}-v1.wav")
set(v2_out "${OUTDIR}/${NAME}-v2.wav")

execute_process(COMMAND arch -${ARCH} "${RENDER}" ${ARGS} ${V1_ARGS} --plugin "${V1}" --v1-bank "${BANK}" --out "${v1_out}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "v1 render failed:\n${log}")
endif()

execute_process(COMMAND arch -${ARCH} "${RENDER}" ${ARGS} ${V2_ARGS} --loop-dir "${BANK}" --out "${v2_out}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "v2 render failed:\n${log}")
endif()

execute_process(COMMAND "${COMPARE}" "${v1_out}" "${v2_out}" --skip-a ${SKIP} --skip-b ${SKIP} --max-relative-rms ${LIMIT}
                RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
message("${log}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "v2 differs from v1 by more than ${LIMIT} dB")
endif()
