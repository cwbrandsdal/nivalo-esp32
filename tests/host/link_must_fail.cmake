# An image whose identity and SDK disagree on the environment, or that has no identity or two, must not
# link (NivaloBuildConfig.h, NIVALO_BUILD_IDENTITY_FUNCTION). COMPILER compiles SDK_SOURCE and
# SUPPORT_SOURCE with SDK_DEFINES, and IDENTITY_SOURCE with IDENTITY_DEFINES (IDENTITY_COUNT times: 0, 1
# or 2), each define list comma-separated, then links the objects in WORK. With MESSAGE the link has to
# fail with MESSAGE in its output (a compile that fails, or a link that fails without it, does not
# count); without, it has to succeed: the same files link when they agree. Run with cmake -P from
# tests/host/CMakeLists.txt.
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(compile source defines object)
    string(REPLACE "," ";" defines "${defines}")
    set(flags)
    foreach(define IN LISTS defines)
        list(APPEND flags "-D${define}")
    endforeach()
    execute_process(
        COMMAND "${COMPILER}" -std=c++11 -c "-I${INCLUDE}" ${flags} "${source}" -o "${object}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${source} did not compile with ${defines}:\n${output}")
    endif()
endfunction()

compile("${SDK_SOURCE}" "${SDK_DEFINES}" "${WORK}/sdk.o")
compile("${SUPPORT_SOURCE}" "${SDK_DEFINES}" "${WORK}/support.o")
set(objects "${WORK}/sdk.o" "${WORK}/support.o")
if(IDENTITY_COUNT GREATER 0)
    foreach(index RANGE 1 ${IDENTITY_COUNT})
        compile("${IDENTITY_SOURCE}" "${IDENTITY_DEFINES}" "${WORK}/identity${index}.o")
        list(APPEND objects "${WORK}/identity${index}.o")
    endforeach()
endif()
execute_process(
    COMMAND "${COMPILER}" ${objects} -o "${WORK}/image"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output)
if(NOT DEFINED MESSAGE OR MESSAGE STREQUAL "")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "the image didn't link, though its identity and SDK agree:\n${output}")
    endif()
    return()
endif()
if(result EQUAL 0)
    message(FATAL_ERROR "the image linked; it must fail with: ${MESSAGE}")
endif()
string(FIND "${output}" "${MESSAGE}" found)
if(found EQUAL -1)
    message(FATAL_ERROR "the link failed without \"${MESSAGE}\":\n${output}")
endif()
