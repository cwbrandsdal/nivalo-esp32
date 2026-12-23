# A build profile probe that must not compile: COMPILER checks SOURCE with PROBE defined, and the
# compile has to fail with MESSAGE on one of its error lines (a warning with the same text, or a
# failure for another reason, does not count). Run with cmake -P from tests/host/CMakeLists.txt.
execute_process(
    COMMAND "${COMPILER}" -std=gnu++20 -fsyntax-only "-I${INCLUDE}" "-D${PROBE}" "${SOURCE}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output)
if(result EQUAL 0)
    message(FATAL_ERROR "${PROBE} compiled; it must fail with: ${MESSAGE}")
endif()
string(REGEX MATCHALL "[^\n]*error:[^\n]*" errors "${output}")
string(FIND "${errors}" "${MESSAGE}" found)
if(found EQUAL -1)
    message(FATAL_ERROR "${PROBE} failed without the error \"${MESSAGE}\":\n${output}")
endif()
