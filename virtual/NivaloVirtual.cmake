# The virtual board (README, "Virtual board"): the SDK and a sketch compiled for Linux, so a sketch can run
# as a virtual device on Nivalo Build (nivalo-platform#487). Everything here is compiled only with
# NIVALO_VIRTUAL_BOARD=1: an ESP32 build of the SDK never sees it.
#
# Include this file, set the three dependency folders, then:
#
#   nivalo_virtual_library(<target> CHIP <esp32|esp32s2|esp32s3|esp32c3|esp32c6> ENVIRONMENT <staging|production>
#                          [BOARD <NIVALO_BOARD_* macro of a reference kit>] [COMPILE_ONLY])
#   nivalo_virtual_program(<target> LIBRARY <library target> SOURCES <sketch files...> [PRESET <NIVALO_PRESET_* macro>])
#
# A library is the SDK built for one recipe: a chip target alone (the portable recipe), or a reference kit's
# board (BOARD; the legacy and board-macro lessons build so). The SDK compiles its environment, chip and board
# decisions into its own files, so each recipe and environment needs its own library. A preset is a define
# for the sketch's files only, as in the board recipe (build_src_flags). COMPILE_ONLY builds without optimization:
# for a recipe that is only compiled (a build check), never run.
#
# Every target compiles as gnu++20, exactly, as the board does (Arduino-ESP32 4.0.0): a sketch that compiles for the
# board compiles here, and one that needs a newer standard fails here as it would there.
#
# Dependencies, the versions the firmware pins (library.json, Arduino-ESP32 4.0.0):
#   NIVALO_VIRTUAL_ARDUINOJSON_INCLUDE  a folder whose ArduinoJson.h is ArduinoJson 6.21.6
#   NIVALO_VIRTUAL_PUBSUBCLIENT_SOURCE  PubSubClient 2.8's src/ folder
#   NIVALO_VIRTUAL_MBEDTLS_SOURCE       Mbed TLS 4.1.1's release tree, whose TF-PSA-Crypto 1.1.1 is built with its
#                                       default configuration; or NIVALO_VIRTUAL_MBEDTLS_TARGET, a TF-PSA-Crypto 1.1.1
#                                       library target already built (the host tests' own)

set(NIVALO_VIRTUAL_DIR "${CMAKE_CURRENT_LIST_DIR}")
find_package(Threads REQUIRED)
get_filename_component(NIVALO_VIRTUAL_SDK_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../src" ABSOLUTE)

# The SDK's own files that the virtual board replaces: provisioning (setup access point, claim, USB CLI) by
# the virtual provisioning, the serial ports (UART0, USB CDC) by the board channel.
set(NIVALO_VIRTUAL_REPLACED_SOURCES NivaloProvisioning.cpp NivaloSerialPorts.cpp)

function(nivalo_virtual_check_dependencies)
    set(required NIVALO_VIRTUAL_ARDUINOJSON_INCLUDE NIVALO_VIRTUAL_PUBSUBCLIENT_SOURCE)
    if(NOT DEFINED NIVALO_VIRTUAL_MBEDTLS_TARGET)
        list(APPEND required NIVALO_VIRTUAL_MBEDTLS_SOURCE)
    endif()
    foreach(variable ${required})
        if(NOT DEFINED ${variable} OR NOT EXISTS "${${variable}}")
            message(FATAL_ERROR "The virtual board needs ${variable} (virtual/NivaloVirtual.cmake)")
        endif()
    endforeach()
endfunction()

# TF-PSA-Crypto with its default configuration: the SDK's hashes, keys, signature checks and random numbers. One copy
# serves every library (nothing in it depends on the chip or the environment).
function(nivalo_virtual_mbedtls)
    if(TARGET nivalo_virtual_mbedtls OR DEFINED NIVALO_VIRTUAL_MBEDTLS_TARGET)
        return()
    endif()
    nivalo_virtual_check_dependencies()
    set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NIVALO_VIRTUAL_MBEDTLS_SOURCE}/tf-psa-crypto" "${CMAKE_BINARY_DIR}/nivalo-tf-psa-crypto" EXCLUDE_FROM_ALL)
    add_library(nivalo_virtual_mbedtls INTERFACE)
    target_link_libraries(nivalo_virtual_mbedtls INTERFACE tfpsacrypto)
endfunction()

# The board's C++ dialect, exactly: a minimum (target_compile_features) would let a newer compiler default through.
function(nivalo_virtual_dialect)
    set_target_properties(${ARGN} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
endfunction()

function(nivalo_virtual_library target)
    cmake_parse_arguments(ARG "COMPILE_ONLY" "CHIP;ENVIRONMENT;BOARD" "" ${ARGN})
    nivalo_virtual_check_dependencies()
    nivalo_virtual_mbedtls()
    if(NOT ARG_CHIP MATCHES "^(esp32|esp32s2|esp32s3|esp32c3|esp32c6)$")
        message(FATAL_ERROR "nivalo_virtual_library(${target}): CHIP is esp32, esp32s2, esp32s3, esp32c3 or esp32c6")
    endif()
    if(NOT ARG_ENVIRONMENT MATCHES "^(staging|production)$")
        message(FATAL_ERROR "nivalo_virtual_library(${target}): ENVIRONMENT is staging or production")
    endif()

    file(GLOB sdk_sources "${NIVALO_VIRTUAL_SDK_SOURCE}/*.cpp")
    foreach(replaced ${NIVALO_VIRTUAL_REPLACED_SOURCES})
        list(REMOVE_ITEM sdk_sources "${NIVALO_VIRTUAL_SDK_SOURCE}/${replaced}")
    endforeach()
    file(GLOB core_sources "${NIVALO_VIRTUAL_DIR}/core/src/*.cpp" "${NIVALO_VIRTUAL_DIR}/sdk/*.cpp"
        "${NIVALO_VIRTUAL_DIR}/check/*.cpp")

    # What every part of the library and every program built on it compiles with; the library's parts are object
    # libraries, so each gets its own warning options (a source property would reach every target in the folder).
    add_library(${target}_settings INTERFACE)
    string(TOUPPER "${ARG_CHIP}" chip)
    string(TOUPPER "${ARG_ENVIRONMENT}" environment)
    # The build profile every virtual program shares with its board build: the environment, the identity
    # file (with the environment and the label only: no product, so no over-the-air update), the stock
    # boards' plaintext storage, no status pixel. NIVALO_PORTABLE_TARGET marks a chip target's recipe, as
    # in the SDK's template; a kit's recipe has its board macro instead. ESP_PLATFORM as in the board recipe: the
    # SDK's board profiles read the chip from sdkconfig.h under it, whatever a file includes first.
    target_compile_definitions(${target}_settings INTERFACE
        NIVALO_VIRTUAL_BOARD=1
        ESP_PLATFORM=1
        NIVALO_VIRTUAL_CHIP_${chip}=1
        NIVALO_ENVIRONMENT_${environment}=1
        NIVALO_IDENTITY_SOURCE=1
        NIVALO_ALLOW_PLAINTEXT_NVS=1
        NIVALO_STATUS_NEOPIXEL_ENABLED=0
        ARDUINO=10819
        ARDUINO_ARCH_ESP32=1
        ESP32=1
        ARDUINOJSON_USE_LONG_LONG=1
        ARDUINOJSON_USE_DOUBLE=1)
    # The PlatformIO board's own macro (its manifest's extra_flags), which the board profiles check, and the
    # hardware name a virtual device reports in its birth. The C6 recipe's board (esp32-c6-devkitc-1) sets none, so
    # neither does the virtual C6: a sketch takes the same branch as in its board build.
    set(board_macros esp32 ARDUINO_ESP32_DEV esp32s2 ARDUINO_ESP32S2_DEV esp32s3 ARDUINO_ESP32S3_DEV esp32c3 ARDUINO_ESP32C3_DEV)
    set(board_macro "")
    list(FIND board_macros ${ARG_CHIP} at)
    if(at GREATER_EQUAL 0)
        math(EXPR at "${at} + 1")
        list(GET board_macros ${at} board_macro)
    endif()
    set(names esp32 "ESP32" esp32s2 "ESP32-S2" esp32s3 "ESP32-S3" esp32c3 "ESP32-C3" esp32c6 "ESP32-C6")
    list(FIND names ${ARG_CHIP} at)
    math(EXPR at "${at} + 1")
    list(GET names ${at} chip_name)
    target_compile_definitions(${target}_settings INTERFACE "NIVALO_IOT_HARDWARE_NAME=\"Nivalo virtual ${chip_name}\"")
    if(ARG_BOARD)
        if(ARG_BOARD STREQUAL "NIVALO_BOARD_FEATHER_ESP32" AND ARG_CHIP STREQUAL "esp32")
            set(board_macro ARDUINO_FEATHER_ESP32)
        elseif(NOT (ARG_BOARD STREQUAL "NIVALO_BOARD_S3_DEVKITC_1_N8" AND ARG_CHIP STREQUAL "esp32s3") AND
               NOT (ARG_BOARD STREQUAL "NIVALO_BOARD_C3_DEVKITM_1" AND ARG_CHIP STREQUAL "esp32c3"))
            message(FATAL_ERROR "nivalo_virtual_library(${target}): BOARD is a reference kit of CHIP")
        endif()
        target_compile_definitions(${target}_settings INTERFACE ${ARG_BOARD}=1 ${board_macro}=1)
    else()
        target_compile_definitions(${target}_settings INTERFACE NIVALO_PORTABLE_TARGET=1)
        if(board_macro)
            target_compile_definitions(${target}_settings INTERFACE ${board_macro}=1)
        endif()
    endif()
    target_include_directories(${target}_settings INTERFACE
        "${NIVALO_VIRTUAL_DIR}/core/include"
        "${NIVALO_VIRTUAL_SDK_SOURCE}"
        "${NIVALO_VIRTUAL_DIR}/sdk"
        "${NIVALO_VIRTUAL_ARDUINOJSON_INCLUDE}"
        "${NIVALO_VIRTUAL_PUBSUBCLIENT_SOURCE}")
    if(DEFINED NIVALO_VIRTUAL_MBEDTLS_TARGET)
        target_link_libraries(${target}_settings INTERFACE ${NIVALO_VIRTUAL_MBEDTLS_TARGET} Threads::Threads)
    else()
        target_link_libraries(${target}_settings INTERFACE nivalo_virtual_mbedtls Threads::Threads)
    endif()
    if(ARG_COMPILE_ONLY)
        target_compile_options(${target}_settings INTERFACE -O0)
    endif()
    # The time of day a program's own code reads (time(), gettimeofday()) is the virtual board's: in check mode it
    # follows the sketch's clock (virtual/check/CheckMode.h). The host's libraries keep the host's.
    target_link_options(${target}_settings INTERFACE "LINKER:--wrap=time,--wrap=gettimeofday")

    # The SDK's own files (and PubSubClient) are written for the board's GCC 8 and compiled here as they are. The
    # virtual board's own files are warning-free, and with NIVALO_VIRTUAL_WERROR (the host tests) must stay so.
    add_library(${target}_sdk OBJECT ${sdk_sources} "${NIVALO_VIRTUAL_PUBSUBCLIENT_SOURCE}/PubSubClient.cpp")
    add_library(${target}_core OBJECT ${core_sources})
    target_link_libraries(${target}_sdk PRIVATE ${target}_settings)
    target_link_libraries(${target}_core PRIVATE ${target}_settings)
    if(NOT MSVC)
        target_compile_options(${target}_sdk PRIVATE -w)
        target_compile_options(${target}_core PRIVATE -Wall -Wextra $<$<BOOL:${NIVALO_VIRTUAL_WERROR}>:-Werror>)
    endif()
    add_library(${target} STATIC $<TARGET_OBJECTS:${target}_sdk> $<TARGET_OBJECTS:${target}_core>)
    target_link_libraries(${target} PUBLIC ${target}_settings)
    nivalo_virtual_dialect(${target}_sdk ${target}_core ${target})
    set_target_properties(${target} PROPERTIES NIVALO_VIRTUAL_ENVIRONMENT ${environment})
endfunction()

function(nivalo_virtual_program target)
    cmake_parse_arguments(ARG "" "LIBRARY;PRESET" "SOURCES;DEFINES;LINK" ${ARGN})
    if(NOT TARGET ${ARG_LIBRARY})
        message(FATAL_ERROR "nivalo_virtual_program(${target}): LIBRARY is a nivalo_virtual_library() target")
    endif()
    get_target_property(identity_environment ${ARG_LIBRARY} NIVALO_VIRTUAL_ENVIRONMENT)
    # The build's identity, as Nivalo Build writes it for a virtual program: its environment and the label
    # "virtual", and no product (README, "Build identity").
    set(identity "${CMAKE_CURRENT_BINARY_DIR}/${target}_identity/nivalo_build_identity.cpp")
    file(WRITE "${identity}"
        "#define NIVALO_IDENTITY_ENVIRONMENT_${identity_environment} 1\n"
        "#define NIVALO_IOT_FIRMWARE_VERSION \"virtual\"\n"
        "#include <NivaloBuildIdentity.h>\n")
    # The sketch's files on their own, so a preset's define reaches them only, never the identity or the SDK
    # (build_src_flags in the board recipe).
    add_library(${target}_sketch OBJECT ${ARG_SOURCES})
    target_link_libraries(${target}_sketch PRIVATE ${ARG_LIBRARY})
    if(ARG_PRESET)
        if(NOT ARG_PRESET MATCHES "^NIVALO_PRESET_[A-Z0-9_]+$")
            message(FATAL_ERROR "nivalo_virtual_program(${target}): PRESET is a NIVALO_PRESET_* macro")
        endif()
        target_compile_definitions(${target}_sketch PRIVATE ${ARG_PRESET}=1)
    endif()
    # The sketch's own build flags, and libraries it uses besides the SDK (object libraries built on LIBRARY).
    if(ARG_DEFINES)
        target_compile_definitions(${target}_sketch PRIVATE ${ARG_DEFINES})
    endif()
    foreach(linked ${ARG_LINK})
        target_link_libraries(${target}_sketch PRIVATE ${linked})
    endforeach()
    add_executable(${target} $<TARGET_OBJECTS:${target}_sketch> "${identity}")
    foreach(linked ${ARG_LINK})
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:${linked}>)
    endforeach()
    target_link_libraries(${target} PRIVATE ${ARG_LIBRARY})
    nivalo_virtual_dialect(${target}_sketch ${target})
endfunction()

# nivalo-virtual-init (runs and restarts a program) and nivalo-virtual-gate (starts it only on the run
# supervisor's go-ahead): the two programs a virtual device's sandbox starts with, C only.
function(nivalo_virtual_tools)
    if(TARGET nivalo-virtual-init)
        return()
    endif()
    add_executable(nivalo-virtual-init "${NIVALO_VIRTUAL_DIR}/init/nivalo-virtual-init.c")
    add_executable(nivalo-virtual-gate "${NIVALO_VIRTUAL_DIR}/init/nivalo-virtual-gate.c")
endfunction()
