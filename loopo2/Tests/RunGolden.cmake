# Runs one golden test (see GoldenCases.cmake). Invoked with cmake -P and:
#   RENDER, COMPARE  tool paths
#   FIXTURES         fixtures dir (replaces @F@ in ARGS)
#   OUT              where to write the render
#   GOLDEN           expected output
#   ARGS             render arguments (|-separated)
#   COMPARE_ONLY     if set, never write the golden (variants of a scenario)

string(REPLACE "@F@" "${FIXTURES}" args "${ARGS}")
string(REPLACE "|" ";" args "${args}")
get_filename_component(out_dir "${OUT}" DIRECTORY)
file(MAKE_DIRECTORY "${out_dir}")

execute_process(COMMAND "${RENDER}" ${args} --out "${OUT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "loopo2-render failed (${rc})")
endif()

if(NOT COMPARE_ONLY AND ("$ENV{LOOPO2_UPDATE_GOLDEN}" OR NOT EXISTS "${GOLDEN}"))
    get_filename_component(golden_dir "${GOLDEN}" DIRECTORY)
    file(MAKE_DIRECTORY "${golden_dir}")
    file(COPY_FILE "${OUT}" "${GOLDEN}")
    message(STATUS "Wrote golden ${GOLDEN} -- listen to it before committing")
    return()
endif()

execute_process(COMMAND "${COMPARE}" "${GOLDEN}" "${OUT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "Render differs from ${GOLDEN}. If the change is intended: LOOPO2_UPDATE_GOLDEN=1 ctest -R golden")
endif()
