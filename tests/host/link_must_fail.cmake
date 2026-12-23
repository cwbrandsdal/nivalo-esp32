# An image whose identity and SDK disagree on the environment, or that has no identity or two, must not
# link (NivaloBuildConfig.h, NIVALO_BUILD_IDENTITY_FUNCTION). COMPILER compiles SDK_SOURCE and each of
# SUPPORT_SOURCES with SDK_DEFINES (ARCHIVER puts the latter in a library, as PlatformIO archives the SDK, so
# the link takes only what is referenced), and IDENTITY_SOURCE with IDENTITY_DEFINES (IDENTITY_COUNT times: 0, 1
# or 2), and PROJECT_SOURCE (a sketch file, optional) with IDENTITY_DEFINES, then links the objects in WORK with
# LINK_FLAGS, one flag as it is (its commas are the driver's). With LTO=ON every file compiles and links with
# -flto, and the link drops unused sections (--gc-sections). Every other list is comma-separated. With MESSAGE the link has to fail with MESSAGE in its output (a compile that fails, or a link that fails without it, does not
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
    if(LTO)
        list(APPEND flags -flto -ffunction-sections -fdata-sections)
    endif()
    execute_process(
        COMMAND "${COMPILER}" -std=gnu++20 -c "-I${INCLUDE}" ${flags} "${source}" -o "${object}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${source} did not compile with ${defines}:\n${output}")
    endif()
endfunction()

compile("${SDK_SOURCE}" "${SDK_DEFINES}" "${WORK}/sdk.o")
set(objects "${WORK}/sdk.o")
string(REPLACE "," ";" support "${SUPPORT_SOURCES}")
set(index 0)
set(archived)
foreach(source IN LISTS support)
    math(EXPR index "${index} + 1")
    compile("${source}" "${SDK_DEFINES}" "${WORK}/support${index}.o")
    list(APPEND archived "${WORK}/support${index}.o")
endforeach()
if(LTO)
    # The archive index must name LTO objects' symbols: gcc-ar's plugin writes it.
    get_filename_component(compiler_dir "${COMPILER}" DIRECTORY)
    find_program(lto_archiver NAMES gcc-ar HINTS "${compiler_dir}" NO_DEFAULT_PATH)
    if(lto_archiver)
        set(ARCHIVER "${lto_archiver}")
    endif()
endif()
execute_process(COMMAND "${ARCHIVER}" rcs "${WORK}/libsdk.a" ${archived} RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the SDK's archive could not be made")
endif()
set(link_flags)
if(NOT "${LINK_FLAGS}" STREQUAL "")
    set(link_flags "${LINK_FLAGS}")
endif()
if(LTO)
    list(APPEND link_flags -flto -Wl,--gc-sections)
endif()
if(DEFINED PROJECT_SOURCE AND NOT PROJECT_SOURCE STREQUAL "")
    compile("${PROJECT_SOURCE}" "${IDENTITY_DEFINES}" "${WORK}/project.o")
    list(APPEND objects "${WORK}/project.o")
endif()
if(IDENTITY_COUNT GREATER 0)
    foreach(index RANGE 1 ${IDENTITY_COUNT})
        compile("${IDENTITY_SOURCE}" "${IDENTITY_DEFINES}" "${WORK}/identity${index}.o")
        list(APPEND objects "${WORK}/identity${index}.o")
    endforeach()
endif()
execute_process(
    COMMAND "${COMPILER}" ${objects} "${WORK}/libsdk.a" ${link_flags} -o "${WORK}/image"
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
