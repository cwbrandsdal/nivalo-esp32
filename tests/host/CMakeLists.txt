cmake_minimum_required(VERSION 3.16)
project(nivalo_esp32_host_tests LANGUAGES C CXX)

enable_testing()
# MinGW: avoid picking up an unrelated libstdc++ DLL from PATH at test time.
if(MINGW)
    add_link_options(-static)
endif()
include(FetchContent)

# --- Protocol fixtures -------------------------------------------------------------------------
# The v1.1 tests replay nivalo-protocol's fixtures and vectors. CI checks out the pinned commit
# (.github/nivalo-protocol-ref); locally point NIVALO_PROTOCOL_DIR at a checkout.
if(NOT DEFINED NIVALO_PROTOCOL_DIR AND DEFINED ENV{NIVALO_PROTOCOL_DIR})
    set(NIVALO_PROTOCOL_DIR "$ENV{NIVALO_PROTOCOL_DIR}")
endif()
if(NOT DEFINED NIVALO_PROTOCOL_DIR)
    get_filename_component(NIVALO_PROTOCOL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../nivalo-protocol" ABSOLUTE)
endif()
if(NOT EXISTS "${NIVALO_PROTOCOL_DIR}/fixtures/v1.1/vectors/command-execution.json")
    message(FATAL_ERROR "nivalo-protocol fixtures not found; set NIVALO_PROTOCOL_DIR (now: ${NIVALO_PROTOCOL_DIR})")
endif()
message(STATUS "nivalo-protocol fixtures: ${NIVALO_PROTOCOL_DIR}")

# --- Pinned third-party sources ----------------------------------------------------------------
# ArduinoJson and Mbed TLS at the versions the firmware builds against (ArduinoJson 6.21.6 from
# library.json; Mbed TLS 4.1.1 with TF-PSA-Crypto 1.1.1 is the one bundled with Arduino-ESP32 4.0.0 /
# ESP-IDF 6.1.1). The SDK uses only TF-PSA-Crypto (PSA, PK, PEM, base64), built with its default
# configuration.
# ArduinoJson's single header is vendored (third_party/arduinojson, #103): GitHub's release downloads
# failed CI now and then. It must be the release asset byte for byte.
set(NIVALO_ARDUINOJSON_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/third_party/arduinojson/ArduinoJson-v6.21.6.h")
set(NIVALO_ARDUINOJSON_SHA256 8e68afefdb56071b8a34415539818eae3c974b19c0fa7693017f8418d4c85fe0)
# An edit to the header makes the next build configure again, so the check runs before anything compiles it.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NIVALO_ARDUINOJSON_HEADER}")
file(SHA256 "${NIVALO_ARDUINOJSON_HEADER}" NIVALO_ARDUINOJSON_ACTUAL)
if(NOT NIVALO_ARDUINOJSON_ACTUAL STREQUAL NIVALO_ARDUINOJSON_SHA256)
    message(FATAL_ERROR "${NIVALO_ARDUINOJSON_HEADER} isn't ArduinoJson 6.21.6's release header "
                        "(SHA-256 ${NIVALO_ARDUINOJSON_ACTUAL}, expected ${NIVALO_ARDUINOJSON_SHA256})")
endif()
FetchContent_Declare(
    mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.1/mbedtls-4.1.1.tar.bz2
    URL_HASH SHA256=3359a349e23db3d5536fcee032ae7b2ecbfc08972fab643089b5cbf2a375c98c
    # Download only; its TF-PSA-Crypto is added below.
    SOURCE_SUBDIR do-not-add
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(mbedtls)

set(NIVALO_HOST_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/include")
file(WRITE "${NIVALO_HOST_INCLUDE}/ArduinoJson.h" "#include \"${NIVALO_ARDUINOJSON_HEADER}\"\n")

set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
add_subdirectory("${mbedtls_SOURCE_DIR}/tf-psa-crypto" "${CMAKE_CURRENT_BINARY_DIR}/tf-psa-crypto" EXCLUDE_FROM_ALL)
add_library(nivalo_host_mbedtls INTERFACE)
target_link_libraries(nivalo_host_mbedtls INTERFACE tfpsacrypto)

function(nivalo_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -pedantic)
    endif()
endfunction()

# --- Existing policy tests ---------------------------------------------------------------------
add_executable(nivalo_reconnect_policy_tests
    test_reconnect_policy.cpp
    ../../src/NivaloReconnectPolicy.cpp
)
target_include_directories(nivalo_reconnect_policy_tests PRIVATE ../../src)
target_compile_features(nivalo_reconnect_policy_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_reconnect_policy_tests)
add_test(NAME nivalo_reconnect_policy_tests COMMAND nivalo_reconnect_policy_tests)

add_executable(nivalo_cli_provisioning_policy_tests
    test_cli_provisioning_policy.cpp
    ../../src/NivaloCliProvisioningPolicy.cpp
)
target_include_directories(nivalo_cli_provisioning_policy_tests PRIVATE ../../src)
target_compile_features(nivalo_cli_provisioning_policy_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_cli_provisioning_policy_tests)
add_test(NAME nivalo_cli_provisioning_policy_tests COMMAND nivalo_cli_provisioning_policy_tests)

# The board's identity from the chip's six factory bytes on every chip (the C6's default MAC is eight): the ESP32's
# texts as boards were claimed with them, the C6's ID as the claim check takes it.
add_executable(nivalo_hardware_id_tests test_hardware_id.cpp ../../src/NivaloHardwareId.cpp
    ../../src/NivaloCliProvisioningPolicy.cpp)
target_include_directories(nivalo_hardware_id_tests PRIVATE ../../src fakes/mac)
target_compile_features(nivalo_hardware_id_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_hardware_id_tests)
add_test(NAME nivalo_hardware_id_tests COMMAND nivalo_hardware_id_tests)

add_executable(nivalo_cli_frame_tests
    test_cli_frame.cpp
    ../../src/NivaloCliFrame.cpp
)
target_include_directories(nivalo_cli_frame_tests PRIVATE ../../src)
target_compile_features(nivalo_cli_frame_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_cli_frame_tests)
add_test(NAME nivalo_cli_frame_tests COMMAND nivalo_cli_frame_tests)

add_executable(nivalo_cli_transaction_tests test_cli_transaction.cpp)
target_include_directories(nivalo_cli_transaction_tests PRIVATE ../../src)
target_compile_features(nivalo_cli_transaction_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_cli_transaction_tests)
add_test(NAME nivalo_cli_transaction_tests COMMAND nivalo_cli_transaction_tests)

add_executable(nivalo_session_environment_tests test_session_environment.cpp)
target_include_directories(nivalo_session_environment_tests PRIVATE ../../src)
target_compile_features(nivalo_session_environment_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_session_environment_tests)
add_test(NAME nivalo_session_environment_tests COMMAND nivalo_session_environment_tests)

# NivaloConnection::configure(), the one place every path to a broker goes through, as a production
# build and as a developer build, on fakes of PubSubClient and the Wi-Fi clients.
foreach(variant production developer)
    set(target nivalo_connection_endpoint_${variant}_tests)
    add_executable(${target} test_connection_endpoint.cpp ../../src/NivaloConnection.cpp ../../src/NivaloReconnectPolicy.cpp
        fakes/connection/connection_fakes.cpp)
    target_include_directories(${target} PRIVATE ../../src "${CMAKE_CURRENT_SOURCE_DIR}/fakes/connection"
                                                "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
    target_compile_features(${target} PRIVATE cxx_std_11)
    if(variant STREQUAL "production")
        target_compile_definitions(${target} PRIVATE NIVALO_ENVIRONMENT_PRODUCTION=1)
    endif()
    nivalo_warnings(${target})
    add_test(NAME ${target} COMMAND ${target})
endforeach()

# No MQTT try while the station has no address, and the pause started over once it is back, on the same fakes.
add_executable(nivalo_connection_station_tests test_connection_station.cpp ../../src/NivaloConnection.cpp
    ../../src/NivaloReconnectPolicy.cpp fakes/connection/connection_fakes.cpp)
target_include_directories(nivalo_connection_station_tests PRIVATE ../../src "${CMAKE_CURRENT_SOURCE_DIR}/fakes/connection"
                                                             "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_compile_features(nivalo_connection_station_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_connection_station_tests)
add_test(NAME nivalo_connection_station_tests COMMAND nivalo_connection_station_tests)

# A lack of memory said at a broker connection's first failure, and never after a failed name lookup (#190).
add_executable(nivalo_connection_memory_tests test_connection_memory.cpp ../../src/NivaloConnection.cpp
    ../../src/NivaloReconnectPolicy.cpp fakes/connection/connection_fakes.cpp)
target_include_directories(nivalo_connection_memory_tests PRIVATE ../../src "${CMAKE_CURRENT_SOURCE_DIR}/fakes/connection"
                                                            "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_compile_features(nivalo_connection_memory_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_connection_memory_tests)
add_test(NAME nivalo_connection_memory_tests COMMAND nivalo_connection_memory_tests)

# The SUBACKs that mark a session subscribed (NivaloActivityClient.h): only a connection's first two.
add_executable(nivalo_activity_client_tests test_activity_client.cpp)
target_include_directories(nivalo_activity_client_tests PRIVATE ../../src "${CMAKE_CURRENT_SOURCE_DIR}/fakes/connection"
                                                                "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_compile_features(nivalo_activity_client_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_activity_client_tests)
add_test(NAME nivalo_activity_client_tests COMMAND nivalo_activity_client_tests)

# A claim's Wi-Fi attempts (NivaloClaimWifi.h, #115): one failed association never decides a claim.
add_executable(nivalo_claim_wifi_tests test_claim_wifi.cpp)
target_include_directories(nivalo_claim_wifi_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_claim_wifi_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_claim_wifi_tests)
add_test(NAME nivalo_claim_wifi_tests COMMAND nivalo_claim_wifi_tests)

# The station's transmit power (NivaloWifiPower.h, #120): a step lower after failures that point at it.
add_executable(nivalo_wifi_power_tests test_wifi_power.cpp)
target_include_directories(nivalo_wifi_power_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_wifi_power_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_wifi_power_tests)
add_test(NAME nivalo_wifi_power_tests COMMAND nivalo_wifi_power_tests)

# The networks a Wi-Fi scan lists (NivaloWifiScan.h, #115): printable UTF-8 names only, one per SSID.
add_executable(nivalo_wifi_scan_tests test_wifi_scan.cpp)
target_include_directories(nivalo_wifi_scan_tests PRIVATE ../../src)
target_compile_features(nivalo_wifi_scan_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_wifi_scan_tests)
add_test(NAME nivalo_wifi_scan_tests COMMAND nivalo_wifi_scan_tests)

add_executable(nivalo_provisioning_time_policy_tests test_provisioning_time_policy.cpp)
target_include_directories(nivalo_provisioning_time_policy_tests PRIVATE ../../src)
target_compile_features(nivalo_provisioning_time_policy_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_provisioning_time_policy_tests)
add_test(NAME nivalo_provisioning_time_policy_tests COMMAND nivalo_provisioning_time_policy_tests)

# The saved Wi-Fi's tries in an outage, with and without somebody on the setup Wi-Fi (NivaloOutageRetry.h).
add_executable(nivalo_outage_retry_tests test_outage_retry.cpp)
target_include_directories(nivalo_outage_retry_tests PRIVATE ../../src)
target_compile_features(nivalo_outage_retry_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_outage_retry_tests)
add_test(NAME nivalo_outage_retry_tests COMMAND nivalo_outage_retry_tests)

add_executable(nivalo_nivalolink_receive_sequence_tests test_nivalolink_receive_sequence.cpp)
target_include_directories(nivalo_nivalolink_receive_sequence_tests PRIVATE ../../src)
target_compile_features(nivalo_nivalolink_receive_sequence_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_nivalolink_receive_sequence_tests)
add_test(NAME nivalo_nivalolink_receive_sequence_tests COMMAND nivalo_nivalolink_receive_sequence_tests)

add_executable(nivalo_nivalolink_command_poll_policy_tests
    test_nivalolink_command_poll_policy.cpp
    ../../src/NivaloLinkCommandPollPolicy.cpp
)
target_include_directories(nivalo_nivalolink_command_poll_policy_tests PRIVATE ../../src)
target_compile_features(nivalo_nivalolink_command_poll_policy_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_nivalolink_command_poll_policy_tests)
add_test(NAME nivalo_nivalolink_command_poll_policy_tests COMMAND nivalo_nivalolink_command_poll_policy_tests)

# --- Protocol v1.1 -----------------------------------------------------------------------------
# The firmware's own protocol units, compiled for the host against the same libraries.
add_library(nivalo_v11 STATIC
    ../../src/NivaloWire.cpp
    ../../src/NivaloJsonStrict.cpp
    ../../src/NivaloArguments.cpp
    ../../src/NivaloDownlink.cpp
    ../../src/NivaloClock.cpp
    ../../src/NivaloOtaPolicy.cpp
    ../../src/NivaloImageIdentity.cpp
    ../../src/NivaloJournal.cpp
    ../../src/NivaloExecutor.cpp
    ../../src/NivaloCatalog.cpp
    ../../src/NivaloUplink.cpp
    ../../src/NivaloCliProvisioningPolicy.cpp
    ../../src/NivaloClaimResponse.cpp
    ../../src/NivaloSession.cpp
    ../../src/NivaloInvocation.cpp
    ../../src/NivaloUrlHost.cpp
    ../../src/NivaloTrialGuard.cpp
    ../../src/NivaloOtaDownload.cpp
    ../../src/NivaloReadingsLog.cpp
    ../../src/NivaloSleep.cpp
)
target_include_directories(nivalo_v11 PUBLIC ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_v11 PUBLIC cxx_std_11)
# The mock image of the protocol's OTA vectors: product 1111... at security version 7.
target_compile_definitions(nivalo_v11 PUBLIC
    ARDUINOJSON_USE_LONG_LONG=1
    ARDUINOJSON_USE_DOUBLE=1
    NIVALO_PRODUCT_ID="11111111-1111-4111-8111-111111111111"
    NIVALO_SECURITY_VERSION=7
)
target_link_libraries(nivalo_v11 PUBLIC nivalo_host_mbedtls)
nivalo_warnings(nivalo_v11)

foreach(name wire execution ota catalog uplink claim session)
    add_executable(nivalo_v11_${name}_tests test_v11_${name}.cpp)
    target_link_libraries(nivalo_v11_${name}_tests PRIVATE nivalo_v11)
    target_compile_definitions(nivalo_v11_${name}_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
    nivalo_warnings(nivalo_v11_${name}_tests)
    add_test(NAME nivalo_v11_${name}_tests COMMAND nivalo_v11_${name}_tests)
endforeach()

# Stored readings (section 19): the protocol's device vectors on the readings log, on a model of NOR flash, and
# a day of outages with the power cut at every write and erase.
foreach(name stored stored_cuts stored_log)
    add_executable(nivalo_v12_${name}_tests test_v12_${name}.cpp)
    target_link_libraries(nivalo_v12_${name}_tests PRIVATE nivalo_v11)
    target_compile_definitions(nivalo_v12_${name}_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
    nivalo_warnings(nivalo_v12_${name}_tests)
    add_test(NAME nivalo_v12_${name}_tests COMMAND nivalo_v12_${name}_tests)
endforeach()
# The rule tests also run the spool on the flash model.
target_sources(nivalo_v12_stored_log_tests PRIVATE ../../src/NivaloSpool.cpp)

# The clock a board keeps through its own sleep (#171): several starts of one board on the readings log.
add_executable(nivalo_kept_clock_tests test_kept_clock.cpp)
target_link_libraries(nivalo_kept_clock_tests PRIVATE nivalo_v11)
target_compile_definitions(nivalo_kept_clock_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_kept_clock_tests)
add_test(NAME nivalo_kept_clock_tests COMMAND nivalo_kept_clock_tests)

# An update's download, alone (#172): the tries, the waits, the deadline, one result.
add_executable(nivalo_ota_download_tests test_ota_download.cpp ../../src/NivaloSpool.cpp)
target_link_libraries(nivalo_ota_download_tests PRIVATE nivalo_v11)
nivalo_warnings(nivalo_ota_download_tests)
add_test(NAME nivalo_ota_download_tests COMMAND nivalo_ota_download_tests)

# Updates on trial (v1.2, section 11.5): fixtures/v1.2/vectors/trial.json through the executor, the trial guard,
# the image descriptor scanner and the update check, on a model of the board's slots and boot loader.
add_executable(nivalo_v12_trial_tests test_v12_trial.cpp ../../src/NivaloLayout.cpp)
target_link_libraries(nivalo_v12_trial_tests PRIVATE nivalo_v11)
target_compile_definitions(nivalo_v12_trial_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_v12_trial_tests)
add_test(NAME nivalo_v12_trial_tests COMMAND nivalo_v12_trial_tests)

# Sleep (v1.2, section 8.5): the poll's and the end's backBy against fixtures/v1.2/vectors/sleep.json, the device's
# answer to each welcome those vectors give, and NivaloSleep's own rules.
add_executable(nivalo_v12_sleep_tests test_v12_sleep.cpp)
target_link_libraries(nivalo_v12_sleep_tests PRIVATE nivalo_v11)
target_compile_definitions(nivalo_v12_sleep_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_v12_sleep_tests)
add_test(NAME nivalo_v12_sleep_tests COMMAND nivalo_v12_sleep_tests)

# The durable protocol state (NivaloDeviceStore) against a map-backed stand-in for the native NVS
# API, so identity changes and unreadable records are exercised on the real store code.
add_executable(nivalo_v11_store_tests test_v11_store.cpp ../../src/NivaloDeviceStore.cpp
    ../../virtual/sdk/NivaloVirtualSeed.cpp)
target_include_directories(nivalo_v11_store_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../virtual/sdk")
target_link_libraries(nivalo_v11_store_tests PRIVATE nivalo_v11)
target_compile_definitions(nivalo_v11_store_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_v11_store_tests)
add_test(NAME nivalo_v11_store_tests COMMAND nivalo_v11_store_tests)

# The provisioning store (credential records, USB stage, A/B slots, boot decision, commit, setup
# code) against a copy of the code it replaces (main at 15a7fbd) on every boot state, call for call
# on the same stand-in, with the real records, ArduinoJson and protocol state store; console URL
# and MQTT hosts.
add_executable(nivalo_provisioning_store_tests
    test_provisioning_store.cpp
    ../../src/NivaloCredentials.cpp
    ../../src/NivaloDeviceStore.cpp
)
target_include_directories(nivalo_provisioning_store_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_link_libraries(nivalo_provisioning_store_tests PRIVATE nivalo_v11)
# String, as Arduino-ESP32 builds ArduinoJson (fakes/WString.h stands in for it).
target_compile_definitions(nivalo_provisioning_store_tests PRIVATE ARDUINOJSON_ENABLE_ARDUINO_STRING=1)
nivalo_warnings(nivalo_provisioning_store_tests)
add_test(NAME nivalo_provisioning_store_tests COMMAND nivalo_provisioning_store_tests)

# The starter API's service task (Nivalo.cpp): when it starts the device or restarts the board for
# another identity, and the bounded mailbox between the sketch's task and the service, also on two
# real threads.
find_package(Threads REQUIRED)
add_executable(nivalo_service_tests test_service.cpp)
target_include_directories(nivalo_service_tests PRIVATE ../../src "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_compile_features(nivalo_service_tests PRIVATE cxx_std_11)
target_link_libraries(nivalo_service_tests PRIVATE Threads::Threads)
nivalo_warnings(nivalo_service_tests)
add_test(NAME nivalo_service_tests COMMAND nivalo_service_tests)

# The ring of records between two tasks (NivaloRecordRing.h), under the reporter's outbox and the queue in front of the
# flash: records of every length whole and in order, full, wrapped, and on two real threads.
add_executable(nivalo_record_ring_tests test_record_ring.cpp)
target_include_directories(nivalo_record_ring_tests PRIVATE ../../src)
target_compile_features(nivalo_record_ring_tests PRIVATE cxx_std_11)
target_link_libraries(nivalo_record_ring_tests PRIVATE Threads::Threads)
nivalo_warnings(nivalo_record_ring_tests)
add_test(NAME nivalo_record_ring_tests COMMAND nivalo_record_ring_tests)

# The starter API's function handlers and their handoff to the sketch's task (NivaloHandoff,
# NivaloSketchFunctions) on the real executor, arguments and invocation: the final clock check
# before the handler, no effect twice, atomic withdrawal (also on two real threads), argument typing.
add_executable(nivalo_handoff_tests
    test_handoff.cpp
    ../../src/NivaloAckQueue.cpp
    ../../src/NivaloHandoff.cpp
    ../../src/NivaloSdkRegistry.cpp
    ../../src/NivaloSketchFunctions.cpp
)
target_include_directories(nivalo_handoff_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_link_libraries(nivalo_handoff_tests PRIVATE nivalo_v11 Threads::Threads)
target_compile_definitions(nivalo_handoff_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_handoff_tests)
add_test(NAME nivalo_handoff_tests COMMAND nivalo_handoff_tests)

# The starter API's reporting (NivaloReporter) on the real registry, uplink builders and mailbox:
# what the sketch admits is copied, published once and in order on its own identity, and never lost
# to a full outbox, a batch limit or a refused snapshot; also on two real threads.
add_executable(nivalo_reporter_tests
    test_reporter.cpp
    ../../src/NivaloReporter.cpp
    ../../src/NivaloSdkRegistry.cpp
    ../../src/NivaloSpool.cpp
)
target_include_directories(nivalo_reporter_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_link_libraries(nivalo_reporter_tests PRIVATE nivalo_v11 Threads::Threads)
target_compile_definitions(nivalo_reporter_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_reporter_tests)
add_test(NAME nivalo_reporter_tests COMMAND nivalo_reporter_tests)

# Settings (protocol v1.2 section 20): the protocol's settings vectors through NivaloSettings on the real store, each
# set parsed off x/down; exact numbers; a power cut at every byte of a write; the values handed to a second task.
add_executable(nivalo_v12_settings_tests test_v12_settings.cpp ../../src/NivaloSettings.cpp ../../src/NivaloDeviceStore.cpp)
target_include_directories(nivalo_v12_settings_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes")
target_link_libraries(nivalo_v12_settings_tests PRIVATE nivalo_v11 Threads::Threads)
target_compile_definitions(nivalo_v12_settings_tests PRIVATE NIVALO_PROTOCOL_DIR="${NIVALO_PROTOCOL_DIR}")
nivalo_warnings(nivalo_v12_settings_tests)
add_test(NAME nivalo_v12_settings_tests COMMAND nivalo_v12_settings_tests)

# The serial console and CLI replies on one shared, backpressured port: whole console lines only,
# nothing of the console's once a CLI request starts; random interleavings.
add_executable(nivalo_console_cli_tests test_console_cli.cpp)
target_include_directories(nivalo_console_cli_tests PRIVATE ../../src)
target_compile_features(nivalo_console_cli_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_console_cli_tests)
add_test(NAME nivalo_console_cli_tests COMMAND nivalo_console_cli_tests)

# CLI replies on a port that cuts writes short (USB Serial/JTAG while the host is not reading): a
# cut reply costs only itself, with the console on the same port.
add_executable(nivalo_cli_reply_tests test_cli_reply.cpp)
target_include_directories(nivalo_cli_reply_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_cli_reply_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_cli_reply_tests)
add_test(NAME nivalo_cli_reply_tests COMMAND nivalo_cli_reply_tests)

# The flash layout (NivaloLayout.h): the committed chip packs' tables are min4m-v1, nothing else is,
# the running and next partitions must be its slots, and an update stays in them.
add_executable(nivalo_layout_tests test_layout.cpp ../../src/NivaloLayout.cpp)
target_include_directories(nivalo_layout_tests PRIVATE ../../src)
target_compile_features(nivalo_layout_tests PRIVATE cxx_std_11)
target_compile_definitions(nivalo_layout_tests PRIVATE NIVALO_BOARD_PACKS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../board-packs")
target_link_libraries(nivalo_layout_tests PRIVATE nivalo_host_mbedtls)
nivalo_warnings(nivalo_layout_tests)
add_test(NAME nivalo_layout_tests COMMAND nivalo_layout_tests)

# The setup protocol on two streams (UART0 and the chip's USB): partial frames that interleave, replies
# routed to the stream and request that started them, one mutation at a time, a stream unplugged
# during a held mutation.
add_executable(nivalo_cli_session_tests
    test_cli_session.cpp
    ../../src/NivaloCliFrame.cpp
    ../../src/NivaloCliProvisioningPolicy.cpp
)
target_include_directories(nivalo_cli_session_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_cli_session_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_cli_session_tests)
add_test(NAME nivalo_cli_session_tests COMMAND nivalo_cli_session_tests)

# The S2's USB flags (NivaloSerialFlags.h): the esp32s2 chip target's selects the SDK's own USB, and
# NIVALO_SDK_USB_CDC with a core that starts USB before setup(), another chip or hardware USB mode fails.
add_executable(nivalo_serial_flags_tests serial_flags_probe.cpp)
target_include_directories(nivalo_serial_flags_tests PRIVATE ../../src)
target_compile_definitions(nivalo_serial_flags_tests PRIVATE NIVALO_PROBE_ACCEPT_SDK_USB)
nivalo_warnings(nivalo_serial_flags_tests)
add_test(NAME nivalo_serial_flags_tests COMMAND nivalo_serial_flags_tests)
if(NOT MSVC)
    foreach(rejection
            "CDC_ON_BOOT=NIVALO_SDK_USB_CDC needs ARDUINO_USB_CDC_ON_BOOT=0"
            "MSC_ON_BOOT=NIVALO_SDK_USB_CDC needs ARDUINO_USB_MSC_ON_BOOT=0"
            "DFU_ON_BOOT=NIVALO_SDK_USB_CDC needs ARDUINO_USB_DFU_ON_BOOT=0"
            "HARDWARE_USB_MODE=NIVALO_SDK_USB_CDC needs ARDUINO_USB_MODE=0"
            "OTHER_CHIP=NIVALO_SDK_USB_CDC is for the ESP32-S2")
        string(FIND "${rejection}" "=" separator)
        string(SUBSTRING "${rejection}" 0 ${separator} probe)
        math(EXPR start "${separator} + 1")
        string(SUBSTRING "${rejection}" ${start} -1 message)
        string(TOLOWER "nivalo_serial_flags_rejects_${probe}" name)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND} "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DINCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/../../src"
                "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/serial_flags_probe.cpp" "-DPROBE=NIVALO_PROBE_REJECT_${probe}"
                "-DMESSAGE=${message}" -P "${CMAKE_CURRENT_SOURCE_DIR}/compile_must_fail.cmake")
    endforeach()
endif()

# The S2's USB as the SDK starts it: the CDC sized before USB enumerates, a whole request sent at once arrives.
add_executable(nivalo_usb_start_tests
    test_usb_start.cpp
    ../../src/NivaloCliFrame.cpp
    ../../src/NivaloCliProvisioningPolicy.cpp
)
target_include_directories(nivalo_usb_start_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_usb_start_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_usb_start_tests)
add_test(NAME nivalo_usb_start_tests COMMAND nivalo_usb_start_tests)

# The SDK's serial adapter and its console as the S2 builds them, with the SDK's own USB (the esp32s2 chip
# target) and the core's (CDC on boot), on stand-ins for the core's ports (fakes/serial): the ports start
# once per boot, the core's USB is served only with its task and a receive queue, and no console line
# reaches UART0 unless setup is served there. One boot per run, so each scenario is its own test.
foreach(variant sdk core)
    set(target nivalo_serial_ports_${variant}_tests)
    add_executable(${target} test_serial_ports.cpp ../../src/NivaloSerialPorts.cpp ../../src/NivaloConsole.cpp
        ../../src/NivaloUrlHost.cpp)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes/serial" ../../src "${NIVALO_HOST_INCLUDE}")
    target_compile_features(${target} PRIVATE cxx_std_11)
    target_compile_definitions(${target} PRIVATE CONFIG_IDF_TARGET_ESP32S2=1 ARDUINO_USB_MODE=0)
    nivalo_warnings(${target})
endforeach()
target_compile_definitions(nivalo_serial_ports_sdk_tests PRIVATE NIVALO_SDK_USB_CDC=1)
target_compile_definitions(nivalo_serial_ports_core_tests PRIVATE ARDUINO_USB_CDC_ON_BOOT=1)
foreach(scenario sized small-queue failed-start repeat)
    add_test(NAME nivalo_serial_ports_sdk_${scenario} COMMAND nivalo_serial_ports_sdk_tests ${scenario})
endforeach()
foreach(scenario served no-queue no-task)
    add_test(NAME nivalo_serial_ports_core_${scenario} COMMAND nivalo_serial_ports_core_tests ${scenario})
endforeach()

# The S2's TinyUSB CDC as the SDK writes it: ready bus, suspend and resume, deadlines, a new host.
add_executable(nivalo_usb_tx_queue_tests test_usb_tx_queue.cpp)
target_include_directories(nivalo_usb_tx_queue_tests PRIVATE ../../src)
target_compile_features(nivalo_usb_tx_queue_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_usb_tx_queue_tests)
add_test(NAME nivalo_usb_tx_queue_tests COMMAND nivalo_usb_tx_queue_tests)

# The setup button: off touches no pin; on, a stable release arms it and a debounced 3 s hold opens setup.
add_executable(nivalo_setup_button_tests test_setup_button.cpp)
target_include_directories(nivalo_setup_button_tests PRIVATE ../../src)
target_compile_features(nivalo_setup_button_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_setup_button_tests)
add_test(NAME nivalo_setup_button_tests COMMAND nivalo_setup_button_tests)

# The build profile (NivaloBuildConfig.h): the text and UUIDs it accepts at compile time are the ones
# the device accepts at runtime.
add_executable(nivalo_build_config_tests test_build_config.cpp)
target_link_libraries(nivalo_build_config_tests PRIVATE nivalo_v11)
nivalo_warnings(nivalo_build_config_tests)
add_test(NAME nivalo_build_config_tests COMMAND nivalo_build_config_tests)

# The image descriptor and the version label, set by the build flags (NivaloImageIdentity.cpp) and by
# the starter template's generated src/nivalo_build_identity.cpp (NIVALO_IDENTITY_SOURCE=1): the same
# bytes for the same identity, environment and board profile (#80).
foreach(mode FLAGS SOURCE)
    string(TOLOWER "nivalo_build_identity_${mode}_tests" target)
    add_executable(${target} test_build_identity.cpp ../../src/NivaloImageIdentity.cpp ../../src/NivaloOtaPolicy.cpp
        ../../src/NivaloWire.cpp ../../src/NivaloJsonStrict.cpp ../../src/NivaloDownlink.cpp ../../src/NivaloUrlHost.cpp)
    target_include_directories(${target} PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
    target_compile_features(${target} PRIVATE cxx_std_11)
    target_compile_definitions(${target} PRIVATE ARDUINOJSON_USE_LONG_LONG=1 ARDUINOJSON_USE_DOUBLE=1
        CONFIG_IDF_TARGET="esp32s3" CONFIG_IDF_TARGET_ESP32S3=1 ARDUINO_ESP32S3_DEV=1
        NIVALO_ENVIRONMENT_STAGING=1 NIVALO_BOARD_S3_DEVKITC_1_N8=1)
    target_link_libraries(${target} PRIVATE nivalo_host_mbedtls)
    nivalo_warnings(${target})
    add_test(NAME ${target} COMMAND ${target})
endforeach()
# A build from flags is as before #95: a stray NIVALO_IDENTITY_ENVIRONMENT_* (0 here) is no concern of its.
target_compile_definitions(nivalo_build_identity_flags_tests PRIVATE
    NIVALO_PRODUCT_ID="0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c" NIVALO_SECURITY_VERSION=2147483647 NIVALO_IOT_FIRMWARE_VERSION="1.2.0"
    NIVALO_IDENTITY_ENVIRONMENT_STAGING=0)
target_sources(nivalo_build_identity_source_tests PRIVATE build_identity_source.cpp)

# Only a chip-target recipe's build (NIVALO_PORTABLE_TARGET=1) names its chip target in the descriptor
# extension; any other build without a board profile leaves the field empty, so a chip pack refuses it.
# A kit's preset leaves it the chip target's, also where the identity is compiled with the preset (the
# starter template's src/nivalo_build_identity.cpp gets the sketch's build_src_flags).
foreach(mode PORTABLE UNPROFILED PRESET)
    string(TOLOWER "nivalo_portable_identity_${mode}_tests" target)
    add_executable(${target} test_portable_identity.cpp ../../src/NivaloImageIdentity.cpp ../../src/NivaloOtaPolicy.cpp
        ../../src/NivaloWire.cpp ../../src/NivaloJsonStrict.cpp ../../src/NivaloDownlink.cpp ../../src/NivaloUrlHost.cpp)
    target_include_directories(${target} PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
    target_compile_features(${target} PRIVATE cxx_std_11)
    target_compile_definitions(${target} PRIVATE ARDUINOJSON_USE_LONG_LONG=1 ARDUINOJSON_USE_DOUBLE=1
        CONFIG_IDF_TARGET="esp32s3" CONFIG_IDF_TARGET_ESP32S3=1 NIVALO_ENVIRONMENT_PRODUCTION=1
        NIVALO_PRODUCT_ID="0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c" NIVALO_SECURITY_VERSION=1)
    target_link_libraries(${target} PRIVATE nivalo_host_mbedtls)
    nivalo_warnings(${target})
    add_test(NAME ${target} COMMAND ${target})
endforeach()
# A kit's preset in a chip-target build gives a sketch written for the kits' board profiles its kit's
# pins (README, "Board presets"); without a preset the build defines no profile flag. Each case:
# name|the chip's defines|the preset (- for none).
set(NIVALO_PRESET_PIN_CASES
    "FEATHER|CONFIG_IDF_TARGET=\"esp32\",CONFIG_IDF_TARGET_ESP32=1,ARDUINO_ESP32_DEV=1|NIVALO_PRESET_FEATHERESP32=1"
    "S3|CONFIG_IDF_TARGET=\"esp32s3\",CONFIG_IDF_TARGET_ESP32S3=1,ARDUINO_ESP32S3_DEV=1|NIVALO_PRESET_ESP32_S3_DEVKITC_1=1"
    "C3|CONFIG_IDF_TARGET=\"esp32c3\",CONFIG_IDF_TARGET_ESP32C3=1,ARDUINO_ESP32C3_DEV=1|NIVALO_PRESET_ESP32_C3_DEVKITM_1=1"
    "C6|CONFIG_IDF_TARGET=\"esp32c6\",CONFIG_IDF_TARGET_ESP32C6=1|NIVALO_PRESET_ESP32_C6_DEVKITC_1=1"
    "BARE|CONFIG_IDF_TARGET=\"esp32\",CONFIG_IDF_TARGET_ESP32=1,ARDUINO_ESP32_DEV=1|-")
foreach(case IN LISTS NIVALO_PRESET_PIN_CASES)
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 name)
    list(GET fields 1 chip)
    list(GET fields 2 preset)
    string(REPLACE "," ";" defines "${chip}")
    if(NOT preset STREQUAL "-")
        list(APPEND defines "${preset}")
    endif()
    string(TOLOWER "nivalo_preset_pins_${name}_tests" target)
    add_executable(${target} test_preset_pins.cpp)
    target_include_directories(${target} PRIVATE ../../src)
    target_compile_definitions(${target} PRIVATE NIVALO_PORTABLE_TARGET=1 ${defines})
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
    nivalo_warnings(${target})
    add_test(NAME ${target} COMMAND ${target})
endforeach()

# The OTA decision on a downloaded image (NivaloUpdateCheck.h): an invalid descriptor extension is refused,
# a missing one is a legacy update, a chip-target image needs its chip, flash that isn't octal and its measured layout.
add_executable(nivalo_update_check_tests test_update_check.cpp ../../src/NivaloImageIdentity.cpp ../../src/NivaloOtaPolicy.cpp
    ../../src/NivaloLayout.cpp ../../src/NivaloWire.cpp ../../src/NivaloJsonStrict.cpp ../../src/NivaloDownlink.cpp
    ../../src/NivaloUrlHost.cpp)
target_include_directories(nivalo_update_check_tests PRIVATE ../../src "${NIVALO_HOST_INCLUDE}")
target_compile_features(nivalo_update_check_tests PRIVATE cxx_std_11)
target_compile_definitions(nivalo_update_check_tests PRIVATE ARDUINOJSON_USE_LONG_LONG=1 ARDUINOJSON_USE_DOUBLE=1
    CONFIG_IDF_TARGET="esp32s3" CONFIG_IDF_TARGET_ESP32S3=1 NIVALO_ENVIRONMENT_PRODUCTION=1 NIVALO_PORTABLE_TARGET=1
    NIVALO_PRODUCT_ID="0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c" NIVALO_SECURITY_VERSION=1)
target_link_libraries(nivalo_update_check_tests PRIVATE nivalo_host_mbedtls)
nivalo_warnings(nivalo_update_check_tests)
add_test(NAME nivalo_update_check_tests COMMAND nivalo_update_check_tests)
# How a download is written into its slot (NivaloStagedImage.h): its first block, with the image header,
# stays erased until the image is accepted.
# A failed esp_ota_begin() is aborted, so the next update of the slot can begin on the same start.
add_executable(nivalo_ota_begin_tests test_ota_begin.cpp)
target_include_directories(nivalo_ota_begin_tests PRIVATE ../../src)
target_compile_features(nivalo_ota_begin_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_ota_begin_tests)
add_test(NAME nivalo_ota_begin_tests COMMAND nivalo_ota_begin_tests)
set_tests_properties(nivalo_ota_begin_tests PROPERTIES PASS_REGULAR_EXPRESSION "ota begin: ok" FAIL_REGULAR_EXPRESSION "FAILED")

add_executable(nivalo_staged_image_tests test_staged_image.cpp)
target_include_directories(nivalo_staged_image_tests PRIVATE ../../src)
target_compile_features(nivalo_staged_image_tests PRIVATE cxx_std_11)
nivalo_warnings(nivalo_staged_image_tests)
add_test(NAME nivalo_staged_image_tests COMMAND nivalo_staged_image_tests)

# The Adafruit DAP fork's STM32 driver (third_party/adafruit-dap-nivalo) against a fake debugger (#31): a
# failed or short transfer comes back as a failure, never as bytes the target didn't send, and every flash
# wait ends. AddressSanitizer catches a copy past the debugger's reply buffer. The driver is GCC code (format
# attributes, packed bit-fields), as the ESP32 toolchain builds it, so MSVC skips it.
if(NOT MSVC)
    set(NIVALO_DAP_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/adafruit-dap-nivalo/source")
    add_executable(nivalo_dap_transfer_tests test_dap_transfer.cpp
        "${NIVALO_DAP_SOURCE}/Adafruit_DAP.cpp" "${NIVALO_DAP_SOURCE}/Adafruit_DAP_STM32.cpp")
    target_include_directories(nivalo_dap_transfer_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fakes/dap"
                                                                 "${NIVALO_DAP_SOURCE}")
    target_compile_definitions(nivalo_dap_transfer_tests PRIVATE ARDUINO=10817)
    target_compile_features(nivalo_dap_transfer_tests PRIVATE cxx_std_11)
    nivalo_warnings(nivalo_dap_transfer_tests)
    if(NOT MINGW)
        target_compile_options(nivalo_dap_transfer_tests PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all)
        target_link_options(nivalo_dap_transfer_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME nivalo_dap_transfer_tests COMMAND nivalo_dap_transfer_tests)
    # A flash wait that never ends hangs the test; fail it instead.
    set_tests_properties(nivalo_dap_transfer_tests PROPERTIES TIMEOUT 120)
endif()
target_compile_definitions(nivalo_portable_identity_portable_tests PRIVATE NIVALO_PORTABLE_TARGET=1 EXPECT_BOARD_PROFILE="esp32s3")
target_compile_definitions(nivalo_portable_identity_unprofiled_tests PRIVATE EXPECT_BOARD_PROFILE="")
target_compile_definitions(nivalo_portable_identity_preset_tests PRIVATE NIVALO_PORTABLE_TARGET=1
    NIVALO_PRESET_ESP32_S3_DEVKITC_1=1 EXPECT_BOARD_PROFILE="esp32s3")
target_compile_definitions(nivalo_build_identity_source_tests PRIVATE NIVALO_IDENTITY_SOURCE=1)

# With NIVALO_IDENTITY_SOURCE=1 the identity's environment is bound to the SDK's at link time
# (NIVALO_BUILD_IDENTITY_FUNCTION): an identity of another environment (one set only for the sketch's
# files, as build_src_flags would), none, or two don't link, on the version label's path and on the
# claim check's, also with NIVALO_IDENTITY_TRANSLATION_UNIT set project-wide; an identity of the SDK's own
# environment does (link_must_fail.cmake). The starter template's --require-defined=nivalo_build_identity
# (REQUIRED) makes an image without the identity fail to link even when its sketch never reaches the SDK.
# Each case: name, the identity's defines, the SDK's defines (- for none), how many identities, the
# message its link must fail with (- for a link that must succeed), whether it links as the
# template does (REQUIRED) or not (-), whether a project file defines the claim check itself (PROJECT, the
# provisioning path binds the claim all the same), and whether it compiles and links with LTO and
# --gc-sections (LTO).
if(NOT MSVC)
    set(NIVALO_IDENTITY_LINKS
        "AGREE_STAGING|NIVALO_ENVIRONMENT_STAGING=1|NIVALO_ENVIRONMENT_STAGING=1|1|-|REQUIRED|-|-"
        "AGREE_PRODUCTION_CLAIM|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_PRODUCTION=1,NIVALO_PROBE_CLAIM_ONLY=1|1|-|REQUIRED|-|-"
        "AGREE_PRODUCTION_CLAIM_LTO|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_PRODUCTION=1,NIVALO_PROBE_CLAIM_ONLY=1|1|-|REQUIRED|-|LTO"
        "PRODUCTION_IDENTITY_STAGING_SDK|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1|1|nivalo_build_identity_staging|-|-|-"
        "PRODUCTION_IDENTITY_STAGING_CLAIM|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_PROBE_CLAIM_ONLY=1|1|nivalo_build_identity_staging|-|-|-"
        "PRODUCTION_IDENTITY_STAGING_CLAIM_LTO|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_PROBE_CLAIM_ONLY=1|1|nivalo_build_identity_staging|-|-|LTO"
        "STAGING_IDENTITY_PRODUCTION_SDK|NIVALO_ENVIRONMENT_STAGING=1|NIVALO_ENVIRONMENT_PRODUCTION=1|1|nivalo_build_identity_production|-|-|-"
        "ENVIRONMENT_ONLY_FOR_THE_IDENTITY|NIVALO_ENVIRONMENT_PRODUCTION=1|-|1|nivalo_build_identity_developer|-|-|-"
        "MARKER_ON_THE_SDK|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_IDENTITY_TRANSLATION_UNIT=1|1|nivalo_build_identity_staging|-|-|-"
        "MARKER_ON_THE_SDK_CLAIM|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_IDENTITY_TRANSLATION_UNIT=1,NIVALO_PROBE_CLAIM_ONLY=1|1|nivalo_build_identity_staging|-|-|-"
        "PROJECT_CLAIM_CHECK|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_PROBE_PROVISIONING=1|1|nivalo_build_identity_staging|-|PROJECT|-"
        "PROJECT_CLAIM_CHECK_LTO|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_PROBE_PROVISIONING=1|1|nivalo_build_identity_staging|-|PROJECT|LTO"
        "PROJECT_CLAIM_CHECK_AGREE_LTO|NIVALO_ENVIRONMENT_STAGING=1|NIVALO_ENVIRONMENT_STAGING=1,NIVALO_PROBE_PROVISIONING=1|1|-|REQUIRED|PROJECT|LTO"
        "NO_IDENTITY|NIVALO_ENVIRONMENT_STAGING=1|NIVALO_ENVIRONMENT_STAGING=1|0|nivalo_build_identity_staging|-|-|-"
        "TWO_IDENTITIES|NIVALO_ENVIRONMENT_STAGING=1|NIVALO_ENVIRONMENT_STAGING=1|2|multiple definition|-|-|-"
        "EMPTY_SKETCH_WITH_IDENTITY|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_PRODUCTION=1,NIVALO_PROBE_EMPTY=1|1|-|REQUIRED|-|-"
        "EMPTY_SKETCH_WITHOUT_IDENTITY|NIVALO_ENVIRONMENT_PRODUCTION=1|NIVALO_ENVIRONMENT_PRODUCTION=1,NIVALO_PROBE_EMPTY=1|0|nivalo_build_identity|REQUIRED|-|-")
    foreach(case IN LISTS NIVALO_IDENTITY_LINKS)
        string(REPLACE "|" ";" fields "${case}")
        list(GET fields 0 probe)
        list(GET fields 1 identity)
        list(GET fields 2 sdk)
        list(GET fields 3 count)
        list(GET fields 4 message)
        list(GET fields 5 required)
        list(GET fields 6 own_claim_check)
        list(GET fields 7 lto)
        set(project_source "")
        if(own_claim_check STREQUAL "PROJECT")
            set(project_source "${CMAKE_CURRENT_SOURCE_DIR}/build_identity_project_claim_check.cpp")
        endif()
        set(lto_flag OFF)
        if(lto STREQUAL "LTO")
            set(lto_flag ON)
        endif()
        set(link_flags "")
        if(required STREQUAL "REQUIRED")
            set(link_flags "-Wl,--require-defined=nivalo_build_identity")
        endif()
        set(sdk_defines "NIVALO_IDENTITY_SOURCE=1")
        if(NOT sdk STREQUAL "-")
            string(APPEND sdk_defines ",${sdk}")
        endif()
        if(message STREQUAL "-")
            set(message "")
        endif()
        string(TOLOWER "nivalo_build_identity_link_${probe}" name)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND} "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DARCHIVER=${CMAKE_AR}"
                "-DINCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/../../src" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/identity-links/${probe}"
                "-DSDK_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/build_identity_environment_probe.cpp"
                "-DSUPPORT_SOURCES=${CMAKE_CURRENT_SOURCE_DIR}/../../src/NivaloUrlHost.cpp,${CMAKE_CURRENT_SOURCE_DIR}/../../src/NivaloBuildConfig.cpp"
                "-DSDK_DEFINES=${sdk_defines}" "-DLINK_FLAGS=${link_flags}"
                "-DIDENTITY_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/build_identity_probe_source.cpp"
                "-DIDENTITY_DEFINES=NIVALO_IDENTITY_SOURCE=1,${identity}" "-DIDENTITY_COUNT=${count}"
                "-DPROJECT_SOURCE=${project_source}" "-DLTO=${lto_flag}"
                "-DMESSAGE=${message}" -P "${CMAKE_CURRENT_SOURCE_DIR}/link_must_fail.cmake")
    endforeach()
endif()

# Every firmware trust anchor the SDK ships is an ECDSA P-256 public key the device's mbedtls parses.
add_executable(nivalo_firmware_trust_tests test_firmware_trust.cpp ../../src/NivaloFirmwareTrust.cpp)
target_include_directories(nivalo_firmware_trust_tests PRIVATE ../../src)
target_compile_features(nivalo_firmware_trust_tests PRIVATE cxx_std_11)
target_link_libraries(nivalo_firmware_trust_tests PRIVATE nivalo_host_mbedtls)
nivalo_warnings(nivalo_firmware_trust_tests)
add_test(NAME nivalo_firmware_trust_tests COMMAND nivalo_firmware_trust_tests)

# Build profile probes (build_config_probe.cpp), compiled as gnu++20, as Arduino-ESP32 4.0.0 compiles a sketch: each
# valid profile resolves its environment, trust, identity and board as documented...
foreach(probe DEFAULTS DEVELOPER_OWN_KEYS GENERIC_AFTER_PIXEL_DEFAULTS STAGING_FEATHER_USB_ONLY PRODUCTION_S3_BOUND STAGING_C3_BOUND
        PORTABLE_PRESET_FEATHER PORTABLE_PRESET_S3 PORTABLE_PRESET_C3 PORTABLE_PRESET_C6 PORTABLE_BARE KIT_WITH_OWN_PRESET)
    string(TOLOWER "nivalo_build_config_accepts_${probe}" target)
    # The probe compiles NivaloFirmwareTrust.cpp into itself, with its own flags.
    add_executable(${target} build_config_probe.cpp ../../src/NivaloUrlHost.cpp)
    target_include_directories(${target} PRIVATE ../../src)
    target_compile_definitions(${target} PRIVATE NIVALO_PROBE_ACCEPT_${probe})
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
    nivalo_warnings(${target})
    add_test(NAME ${target} COMMAND ${target})
endforeach()

# ...and each invalid input fails to compile, with its own message as an error (compile_must_fail.cmake).
if(NOT MSVC)
    set(NIVALO_BUILD_CONFIG_REJECTIONS
        "BOTH_ENVIRONMENTS=Select one environment"
        "ENVIRONMENT_ZERO=NIVALO_ENVIRONMENT_PRODUCTION selects production: set it to 1"
        "ORIGIN_OF_OTHER_ENVIRONMENT=NIVALO_API_ORIGIN is not this build's environment"
        "CUSTOM_ORIGIN=NIVALO_API_ORIGIN is not this build's environment"
        "CLAIM_URL_OF_OTHER_ENVIRONMENT=NIVALO_DEVICE_CLAIM_URL is not this build's environment"
        "LOCAL_KEY=A staging or production build's firmware signing keys come from the SDK"
        "RESOLVED_ORIGIN=NIVALO_BUILD_* values come from the build profile"
        "RESOLVED_BOARD_PIN=come from the board profile"
        "PRODUCT_UPPERCASE=NIVALO_PRODUCT_ID must be the product's firmware product ID"
        "PRODUCT_ZERO=NIVALO_PRODUCT_ID must be the product's firmware product ID"
        "PRODUCT_NOT_UUID=NIVALO_PRODUCT_ID must be the product's firmware product ID"
        "PRODUCT_WITHOUT_VERSION=Set NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION"
        "PRODUCT_VERSION_ZERO=Set NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION"
        "VERSION_WITHOUT_PRODUCT=Set NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION"
        "VERSION_TOO_LARGE=NIVALO_SECURITY_VERSION must be a whole number"
        "VERSION_NEGATIVE=NIVALO_SECURITY_VERSION must be a whole number"
        "VERSION_FRACTION=NIVALO_SECURITY_VERSION must be a whole number"
        "FIRMWARE_VERSION_EMPTY=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "FIRMWARE_VERSION_TOO_LONG=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "FIRMWARE_VERSION_LEADING_SPACE=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "FIRMWARE_VERSION_CONTROL=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "FIRMWARE_VERSION_NOT_UTF8=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "HARDWARE_NAME_TRAILING_SPACE=NIVALO_IOT_HARDWARE_NAME must be 1-64 bytes of text"
        "PLAINTEXT_NVS_TWO=NIVALO_ALLOW_PLAINTEXT_NVS must be 0 or 1"
        "TWO_BOARDS=Select one board profile"
        "BOARD_ZERO=NIVALO_BOARD_C3_DEVKITM_1 selects the ESP32-C3-DevKitM-1 board profile: set it to 1"
        "BOARD_ON_OTHER_CHIP=NIVALO_BOARD_FEATHER_ESP32 is for the original ESP32 Feather"
        "BOARD_ON_OTHER_BOARD=NIVALO_BOARD_FEATHER_ESP32 is for the Adafruit ESP32 Feather"
        "PRESET_FEATHER_ON_OTHER_CHIP=NIVALO_PRESET_FEATHERESP32 is the Feather ESP32's wiring, but this build is for another chip"
        "PRESET_S3_ON_OTHER_CHIP=NIVALO_PRESET_ESP32_S3_DEVKITC_1 is the ESP32-S3-DevKitC-1's wiring, but this build is for another chip"
        "PRESET_C3_ON_OTHER_CHIP=NIVALO_PRESET_ESP32_C3_DEVKITM_1 is the ESP32-C3-DevKitM-1's wiring, but this build is for another chip"
        "PRESET_C6_ON_OTHER_CHIP=NIVALO_PRESET_ESP32_C6_DEVKITC_1 is the ESP32-C6-DevKitC-1's wiring, but this build is for another chip"
        "TWO_PRESETS=Select one board preset"
        "PRESET_OF_OTHER_KIT=The board preset is another kit's than this build's board profile"
        "IDENTITY_SOURCE_TWO=NIVALO_IDENTITY_SOURCE=1 takes this build's identity from src/nivalo_build_identity.cpp: set it to 1"
        "IDENTITY_SOURCE_WITH_PRODUCT_FLAG=this build's identity comes from src/nivalo_build_identity.cpp only"
        "IDENTITY_SOURCE_WITH_VERSION_FLAG=this build's identity comes from src/nivalo_build_identity.cpp only"
        "IDENTITY_FILE_WITHOUT_SOURCE=defines this build's identity only with -DNIVALO_IDENTITY_SOURCE=1"
        "IDENTITY_FILE_PRODUCT_UPPERCASE=NIVALO_PRODUCT_ID must be the product's firmware product ID"
        "IDENTITY_FILE_PRODUCT_WITHOUT_VERSION=Set NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION"
        "IDENTITY_FILE_FIRMWARE_VERSION_EMPTY=NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text"
        "IDENTITY_FILE_PRODUCTION_IN_STAGING=was rendered for another environment than this build's"
        "IDENTITY_FILE_STAGING_IN_PRODUCTION=was rendered for another environment than this build's"
        "IDENTITY_FILE_UNNAMED_IN_PRODUCTION=was rendered for another environment than this build's"
        "IDENTITY_FILE_ENVIRONMENT_TWO=NIVALO_IDENTITY_ENVIRONMENT_STAGING names the identity's environment"
        "IDENTITY_FILE_ENVIRONMENT_EXPRESSION=NIVALO_IDENTITY_ENVIRONMENT_STAGING names the identity's environment"
        "IDENTITY_ENVIRONMENT_PROJECT_WIDE=NIVALO_IDENTITY_ENVIRONMENT_* may come only from src/nivalo_build_identity.cpp"
        "IDENTITY_FILE_MARKER_PROJECT_WIDE=NIVALO_IDENTITY_TRANSLATION_UNIT is NivaloBuildIdentity.h's own")
    foreach(rejection IN LISTS NIVALO_BUILD_CONFIG_REJECTIONS)
        string(FIND "${rejection}" "=" separator)
        string(SUBSTRING "${rejection}" 0 ${separator} probe)
        math(EXPR start "${separator} + 1")
        string(SUBSTRING "${rejection}" ${start} -1 message)
        string(TOLOWER "nivalo_build_config_rejects_${probe}" name)
        add_test(NAME ${name}
            COMMAND ${CMAKE_COMMAND} "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DINCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/../../src"
                "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/build_config_probe.cpp" "-DPROBE=NIVALO_PROBE_REJECT_${probe}"
                "-DMESSAGE=${message}" -P "${CMAKE_CURRENT_SOURCE_DIR}/compile_must_fail.cmake")
    endforeach()
endif()

# The claim's key (NivaloClaimKey): made and used to sign here, and checked by an independent implementation, Python's
# cryptography: P-256, the private key is the public one's, the signature verifies, two keys differ.
add_executable(nivalo_claim_key_tests test_claim_key.cpp ../../src/NivaloClaimKey.cpp)
target_include_directories(nivalo_claim_key_tests PRIVATE ../../src)
target_compile_features(nivalo_claim_key_tests PRIVATE cxx_std_11)
target_link_libraries(nivalo_claim_key_tests PRIVATE nivalo_host_mbedtls)
nivalo_warnings(nivalo_claim_key_tests)

# Every uplink the firmware builds is checked against the protocol's reference model.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME nivalo_claim_key_tests
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_claim_key.py" $<TARGET_FILE:nivalo_claim_key_tests>)
    set(NIVALO_UPLINK_SAMPLES "${CMAKE_CURRENT_BINARY_DIR}/uplink-samples.json")
    set_tests_properties(nivalo_v11_uplink_tests PROPERTIES
        ENVIRONMENT "NIVALO_UPLINK_SAMPLES=${NIVALO_UPLINK_SAMPLES}"
        FIXTURES_SETUP nivalo_uplink_samples)
    add_test(NAME nivalo_v11_uplink_reference_model
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../validate_v11_uplinks.py"
            --protocol "${NIVALO_PROTOCOL_DIR}" --samples "${NIVALO_UPLINK_SAMPLES}")
    set_tests_properties(nivalo_v11_uplink_reference_model PROPERTIES FIXTURES_REQUIRED nivalo_uplink_samples)
    # Every poll the settings test builds, through the same model.
    set(NIVALO_SETTINGS_SAMPLES "${CMAKE_CURRENT_BINARY_DIR}/settings-samples.json")
    set_tests_properties(nivalo_v12_settings_tests PROPERTIES
        ENVIRONMENT "NIVALO_SETTINGS_SAMPLES=${NIVALO_SETTINGS_SAMPLES}"
        FIXTURES_SETUP nivalo_settings_samples)
    add_test(NAME nivalo_v12_settings_reference_model
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/../validate_v11_uplinks.py"
            --protocol "${NIVALO_PROTOCOL_DIR}" --samples "${NIVALO_SETTINGS_SAMPLES}" --routes x/up)
    set_tests_properties(nivalo_v12_settings_reference_model PROPERTIES FIXTURES_REQUIRED nivalo_settings_samples)
endif()

# --- Virtual board (README, "Virtual board") ---------------------------------------------------------------------
# The SDK and sketches compiled for Linux, as Nivalo Build runs a sketch as a virtual device (nivalo-platform#487).
# Linux only: the virtual board is Linux code. The ESP32-C3 chip target for production runs (Hello, and the preset
# check); the other recipes are compiled only, without optimization, to keep CI fast. The lessons are
# nivalo-platform's: its packaging check builds every template on every recipe in the toolchain image.
# PubSubClient 2.8 is library.json's pin; its example sketches are dropped, so arduino-lint never finds them in a
# build folder inside the checkout.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT MSVC)
    FetchContent_Declare(
        pubsubclient
        URL https://github.com/knolleary/pubsubclient/archive/refs/tags/v2.8.tar.gz
        URL_HASH SHA256=f94bdfdc62bddaf89fcb680986ee3691369660f2fa7751d9414370c6d1c83b3d
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(pubsubclient)
    set(NIVALO_VIRTUAL_ARDUINOJSON_INCLUDE "${NIVALO_HOST_INCLUDE}")
    set(NIVALO_VIRTUAL_PUBSUBCLIENT_SOURCE "${pubsubclient_SOURCE_DIR}/src")
    # The host tests' mbedTLS has what the SDK's files use; a full configuration is the toolchain image's.
    set(NIVALO_VIRTUAL_MBEDTLS_TARGET nivalo_host_mbedtls)
    set(NIVALO_VIRTUAL_WERROR ON)
    include(../../virtual/NivaloVirtual.cmake)
    nivalo_virtual_tools()
    nivalo_virtual_library(nivalo_virtual_esp32c3_production CHIP esp32c3 ENVIRONMENT production)
    nivalo_virtual_program(nivalo_virtual_hello LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES ../../templates/platformio/src/main.cpp)
    nivalo_warnings(nivalo-virtual-init)
    nivalo_warnings(nivalo-virtual-gate)
    # The gate's go-ahead receipt: the real gate against a fake run supervisor. A whole 'A' gets a 'K', then the program
    # runs; an 'X' or a zero limit gets neither.
    add_executable(nivalo_virtual_gate_tests test_virtual_gate.cpp)
    nivalo_warnings(nivalo_virtual_gate_tests)
    add_test(NAME nivalo_virtual_gate COMMAND nivalo_virtual_gate_tests $<TARGET_FILE:nivalo-virtual-gate>)
    set_tests_properties(nivalo_virtual_gate PROPERTIES PASS_REGULAR_EXPRESSION "gate: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 60)
    # A preset for another chip fails as in the board build, with the SDK's own message.
    nivalo_virtual_program(nivalo_virtual_preset_mismatch LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES ../../templates/platformio/src/main.cpp PRESET NIVALO_PRESET_FEATHERESP32)
    set_target_properties(nivalo_virtual_preset_mismatch nivalo_virtual_preset_mismatch_sketch PROPERTIES EXCLUDE_FROM_ALL ON)
    add_test(NAME nivalo_virtual_preset_mismatch
        COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target nivalo_virtual_preset_mismatch_sketch)
    set_tests_properties(nivalo_virtual_preset_mismatch PROPERTIES
        PASS_REGULAR_EXPRESSION "NIVALO_PRESET_FEATHERESP32 is the Feather ESP32's wiring, but this build is for another chip")
    # The same with the board profiles included first, and SPI.h included after the SDK (which includes it for its
    # bridge): neither verdict depends on the order of a sketch's includes.
    nivalo_virtual_program(nivalo_virtual_preset_header_first LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_preset_header_first.cpp PRESET NIVALO_PRESET_FEATHERESP32)
    nivalo_virtual_program(nivalo_virtual_spi_after_sdk LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_spi_after_sdk.cpp)
    nivalo_virtual_program(nivalo_virtual_spi_hidden LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_spi_hidden.cpp)
    # Settings as a sketch writes them compile (designated options, onSettings, reports); one of a type Nivalo.setting()
    # doesn't take fails in the SDK's words.
    nivalo_virtual_program(nivalo_virtual_settings LIBRARY nivalo_virtual_esp32c3_production SOURCES virtual_settings.cpp)
    nivalo_virtual_program(nivalo_virtual_setting_type LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_setting_type.cpp)
    foreach(refused nivalo_virtual_preset_header_first nivalo_virtual_spi_after_sdk nivalo_virtual_spi_hidden
                    nivalo_virtual_setting_type)
        set_target_properties(${refused} ${refused}_sketch PROPERTIES EXCLUDE_FROM_ALL ON)
        add_test(NAME ${refused} COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target ${refused}_sketch)
    endforeach()
    set_tests_properties(nivalo_virtual_preset_header_first PROPERTIES
        PASS_REGULAR_EXPRESSION "NIVALO_PRESET_FEATHERESP32 is the Feather ESP32's wiring, but this build is for another chip")
    set_tests_properties(nivalo_virtual_spi_after_sdk PROPERTIES
        PASS_REGULAR_EXPRESSION "SPI isn't available on the virtual device")
    # GCC quotes the name with ' or with typographic quotes, by locale.
    set_tests_properties(nivalo_virtual_spi_hidden PROPERTIES PASS_REGULAR_EXPRESSION "SPI[^ ]* was not declared")
    set_tests_properties(nivalo_virtual_setting_type PROPERTIES
        PASS_REGULAR_EXPRESSION "takes a variable of the sketch's own of type float, double, int, long, bool or String")
    # A claimed board that restarts without a network has the values it kept on the line after Nivalo.begin(): the
    # starter API on a v1.2 library (the virtual board's own speaks v1.1, which has no settings).
    nivalo_virtual_library(nivalo_virtual_esp32c3_v12 CHIP esp32c3 ENVIRONMENT production)
    target_compile_definitions(nivalo_virtual_esp32c3_v12_settings INTERFACE NIVALO_VIRTUAL_V12=1)
    nivalo_virtual_program(nivalo_virtual_settings_offline LIBRARY nivalo_virtual_esp32c3_v12
                           SOURCES virtual_settings_offline.cpp)
    add_test(NAME nivalo_virtual_settings_offline COMMAND nivalo_virtual_settings_offline)
    set_tests_properties(nivalo_virtual_settings_offline PROPERTIES
        ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET=;NIVALO_VIRTUAL_MQTT_SOCKET=;NIVALO_VIRTUAL_STATE_FILE=${CMAKE_CURRENT_BINARY_DIR}/virtual-settings-offline.bin;NIVALO_VIRTUAL_IDENTITY=${CMAKE_CURRENT_BINARY_DIR}/virtual-settings-offline.json"
        PASS_REGULAR_EXPRESSION "settings offline: ok"
        FAIL_REGULAR_EXPRESSION "FAILED"
        TIMEOUT 20)
    # These five build a target of this build tree, so they take turns when ctest runs tests side by side.
    set_tests_properties(nivalo_virtual_preset_mismatch nivalo_virtual_preset_header_first nivalo_virtual_spi_after_sdk
        nivalo_virtual_spi_hidden nivalo_virtual_setting_type PROPERTIES RESOURCE_LOCK nivalo_build_tree)

    # The virtual provisioning never re-seeds a store that held this device's history: after enrolment the boot
    # counter is lost, or the boot counter and the journal, and a second begin() must end as state lost.
    nivalo_virtual_program(nivalo_virtual_provisioning_partial LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_provisioning_partial.cpp)
    foreach(lose boot both)
        add_test(NAME nivalo_virtual_provisioning_lost_${lose} COMMAND nivalo_virtual_provisioning_partial)
        set_tests_properties(nivalo_virtual_provisioning_lost_${lose} PROPERTIES
            ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET=;NIVALO_TEST_LOSE=${lose};NIVALO_VIRTUAL_STATE_FILE=${CMAKE_CURRENT_BINARY_DIR}/virtual-provisioning-${lose}.bin;NIVALO_VIRTUAL_IDENTITY=${CMAKE_CURRENT_BINARY_DIR}/virtual-provisioning-${lose}.json;NIVALO_VIRTUAL_FIRST_START=1"
            PASS_REGULAR_EXPRESSION "enrolled.*stored state is gone"
            FAIL_REGULAR_EXPRESSION "re-seeded"
            TIMEOUT 20)
    endforeach()
    # Two begin() calls at once on a fresh store: one enrols, the other keeps; neither ends the run.
    add_test(NAME nivalo_virtual_provisioning_concurrent COMMAND nivalo_virtual_provisioning_partial)
    set_tests_properties(nivalo_virtual_provisioning_concurrent PROPERTIES
        ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET=;NIVALO_TEST_LOSE=none-concurrent;NIVALO_VIRTUAL_STATE_FILE=${CMAKE_CURRENT_BINARY_DIR}/virtual-provisioning-concurrent.bin;NIVALO_VIRTUAL_IDENTITY=${CMAKE_CURRENT_BINARY_DIR}/virtual-provisioning-concurrent.json;NIVALO_VIRTUAL_FIRST_START=1"
        PASS_REGULAR_EXPRESSION "both ready in 20 of 20"
        TIMEOUT 20)

    # A run's starts from the platform's seed: the first start enrols from it, a restart keeps the store (a claim
    # included), a restart without its store ends as state lost.
    nivalo_virtual_program(nivalo_virtual_seed_runs LIBRARY nivalo_virtual_esp32c3_production SOURCES virtual_seed_runs.cpp)
    add_test(NAME nivalo_virtual_seed_runs COMMAND nivalo_virtual_seed_runs)
    set_tests_properties(nivalo_virtual_seed_runs PROPERTIES
        ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET=;NIVALO_VIRTUAL_STATE_FILE=${CMAKE_CURRENT_BINARY_DIR}/virtual-seed-runs.bin;NIVALO_VIRTUAL_IDENTITY=${CMAKE_CURRENT_BINARY_DIR}/virtual-seed-runs.json"
        PASS_REGULAR_EXPRESSION "seed runs: ok"
        FAIL_REGULAR_EXPRESSION "FAILED"
        TIMEOUT 20)

    # Sleep through the real NivaloDevice (v1.2, sections 8.5 and 19.2): a board that can't reach Nivalo has its reading
    # in flash before it sleeps, and the next start finds it. The virtual board runs the sleep only in this test.
    nivalo_virtual_program(nivalo_virtual_sleep_offline LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_sleep_offline.cpp)
    add_test(NAME nivalo_virtual_sleep_offline COMMAND nivalo_virtual_sleep_offline)
    set_tests_properties(nivalo_virtual_sleep_offline PROPERTIES
        ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET="
        PASS_REGULAR_EXPRESSION "sleep offline: ok"
        FAIL_REGULAR_EXPRESSION "FAILED"
        TIMEOUT 20)

    # --- Checks (README, "Checks") ---
    # The checks file reader, on every file of checks/examples.json: what each means, or why it is refused.
    add_executable(nivalo_checks_read_tool checks_read_tool.cpp ../../virtual/check/CheckFile.cpp)
    target_include_directories(nivalo_checks_read_tool PRIVATE ../../virtual/check)
    nivalo_warnings(nivalo_checks_read_tool)
    # A result line stays within its reader's 2,048 bytes and valid JSON, whatever text the sketch puts into seen.
    add_executable(nivalo_check_result_tests test_check_result.cpp ../../virtual/check/CheckRun.cpp
        ../../virtual/check/CheckFile.cpp)
    target_include_directories(nivalo_check_result_tests PRIVATE ../../virtual/check "${NIVALO_HOST_INCLUDE}")
    set_target_properties(nivalo_check_result_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
    nivalo_warnings(nivalo_check_result_tests)
    add_test(NAME nivalo_check_result_tests COMMAND nivalo_check_result_tests)
    # The Adafruit BME280 and BMP280 drivers, unchanged, on the virtual board's Wire: check mode's sensor models are
    # proven through the real libraries. Their example sketches are dropped, as PubSubClient's.
    FetchContent_Declare(adafruit_busio
        URL https://github.com/adafruit/Adafruit_BusIO/archive/refs/tags/1.17.4.tar.gz
        URL_HASH SHA256=59efa3acd5466e381c1b0313d5f0e824832db1bb24e4e328667e12b7d235d56d
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(adafruit_sensor
        URL https://github.com/adafruit/Adafruit_Sensor/archive/refs/tags/1.2.0.tar.gz
        URL_HASH SHA256=96fd6d6c235fd59090dff41caa43fd747104cf6719bc3fb9a5901d2573905c35
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(adafruit_bme280
        URL https://github.com/adafruit/Adafruit_BME280_Library/archive/refs/tags/2.3.0.tar.gz
        URL_HASH SHA256=0dce42a4de868fdbf8792f710634679818aab6a3600b6acdecad907357db5379
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(adafruit_bmp280
        URL https://github.com/adafruit/Adafruit_BMP280_Library/archive/refs/tags/3.0.0.tar.gz
        URL_HASH SHA256=54018faa0cb89ef25b54c79b1ab274e4010e9b2e41632446c72ac6ceed8f1241
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    # The other sensors' libraries, the versions Nivalo Build offers (the same files as its archives).
    FetchContent_Declare(adafruit_ina219
        URL https://github.com/adafruit/Adafruit_INA219/archive/refs/tags/1.2.3.tar.gz
        URL_HASH SHA256=463624fe54d80b19a96a12d694487c53e8780ddaa152ab332baadd736e8a3e1d
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(adafruit_si7021
        URL https://github.com/adafruit/Adafruit_Si7021/archive/refs/tags/1.5.3.tar.gz
        URL_HASH SHA256=b94c52b4bbdd1af86f80ab5ba7692e001dcbbf38a5b49f92f8a0724432949541
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(adafruit_sht31
        URL https://github.com/adafruit/Adafruit_SHT31/archive/refs/tags/2.2.2.tar.gz
        URL_HASH SHA256=fd32c2eaa484e391627d83594e104727d9f09d4da289d895a65533afaa5ebab8
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(bh1750
        URL https://github.com/claws/BH1750/archive/refs/tags/1.3.0.tar.gz
        URL_HASH SHA256=007e5e63c46ad4867c1994ba4ec3c9179220cb59cce59b790310932836eb77de
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    # DallasTemperature runs on the virtual board's own OneWire (virtual/core/include/OneWire.h): OneWire itself isn't
    # fetched.
    FetchContent_Declare(dallas_temperature
        URL https://github.com/milesburton/Arduino-Temperature-Control-Library/archive/refs/tags/v4.1.0.tar.gz
        URL_HASH SHA256=c4d7916a372ac1af7e1137b91a4200f4e7412fced1344c14b5110c9976d3c77a
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_Declare(dht_sensor
        URL https://github.com/adafruit/DHT-sensor-library/archive/refs/tags/1.4.7.tar.gz
        URL_HASH SHA256=264b6b8a8ba6494e70b28e729972ab090a3b8247b92305be972c82088b096e45
        PATCH_COMMAND ${CMAKE_COMMAND} -E remove_directory examples
        SOURCE_SUBDIR do-not-add DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(adafruit_busio adafruit_sensor adafruit_bme280 adafruit_bmp280 adafruit_ina219
        adafruit_si7021 adafruit_sht31 bh1750 dallas_temperature dht_sensor)
    add_library(nivalo_virtual_sensor_libraries OBJECT
        "${adafruit_busio_SOURCE_DIR}/Adafruit_BusIO_Register.cpp"
        "${adafruit_busio_SOURCE_DIR}/Adafruit_GenericDevice.cpp"
        "${adafruit_busio_SOURCE_DIR}/Adafruit_I2CDevice.cpp"
        "${adafruit_busio_SOURCE_DIR}/Adafruit_SPIDevice.cpp"
        "${adafruit_sensor_SOURCE_DIR}/Adafruit_Sensor.cpp"
        "${adafruit_bme280_SOURCE_DIR}/Adafruit_BME280.cpp"
        "${adafruit_bmp280_SOURCE_DIR}/Adafruit_BMP280.cpp"
        "${adafruit_ina219_SOURCE_DIR}/Adafruit_INA219.cpp"
        "${adafruit_si7021_SOURCE_DIR}/Adafruit_Si7021.cpp"
        "${adafruit_sht31_SOURCE_DIR}/Adafruit_SHT31.cpp"
        "${bh1750_SOURCE_DIR}/src/BH1750.cpp"
        "${dallas_temperature_SOURCE_DIR}/DallasTemperature.cpp"
        "${dht_sensor_SOURCE_DIR}/DHT.cpp"
        "${dht_sensor_SOURCE_DIR}/DHT_U.cpp")
    target_include_directories(nivalo_virtual_sensor_libraries PUBLIC "${adafruit_busio_SOURCE_DIR}"
        "${adafruit_sensor_SOURCE_DIR}" "${adafruit_bme280_SOURCE_DIR}" "${adafruit_bmp280_SOURCE_DIR}"
        "${adafruit_ina219_SOURCE_DIR}" "${adafruit_si7021_SOURCE_DIR}" "${adafruit_sht31_SOURCE_DIR}" "${bh1750_SOURCE_DIR}/src"
        "${dallas_temperature_SOURCE_DIR}" "${dht_sensor_SOURCE_DIR}")
    target_link_libraries(nivalo_virtual_sensor_libraries PRIVATE nivalo_virtual_esp32c3_production)
    target_compile_options(nivalo_virtual_sensor_libraries PRIVATE -w)
    nivalo_virtual_dialect(nivalo_virtual_sensor_libraries)
    # The two proofs, each also built wrong on purpose: the fan example (BME280 on Wire) and the Temperature lesson
    # (an analog pin), with their checks files. checks_runs.json has every run's results; each run goes twice and
    # must answer the same both times. A program that opens a socket isn't checked, nor one that reads a sensor the
    # file doesn't place, and a million rounds of loop() end a run as notFinished. The BME280 and BMP280 models give
    # the real drivers the file's values over their whole ranges, and a call runs through the SDK's dispatcher.
    nivalo_virtual_program(nivalo_checks_fan LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_fan_sketch.cpp LINK nivalo_virtual_sensor_libraries)
    foreach(broken 1 2 3)
        nivalo_virtual_program(nivalo_checks_fan_broken_${broken} LIBRARY nivalo_virtual_esp32c3_production
                               SOURCES checks_fan_sketch.cpp DEFINES FAN_BROKEN=${broken} LINK nivalo_virtual_sensor_libraries)
    endforeach()
    nivalo_virtual_program(nivalo_checks_temperature LIBRARY nivalo_virtual_esp32c3_production
                           PRESET NIVALO_PRESET_ESP32_C3_DEVKITM_1 SOURCES checks_temperature_sketch.cpp)
    nivalo_virtual_program(nivalo_checks_temperature_threshold LIBRARY nivalo_virtual_esp32c3_production
                           PRESET NIVALO_PRESET_ESP32_C3_DEVKITM_1 SOURCES checks_temperature_sketch.cpp
                           DEFINES LESSON_BROKEN=1)
    nivalo_virtual_program(nivalo_checks_temperature_pin LIBRARY nivalo_virtual_esp32c3_production
                           PRESET NIVALO_PRESET_ESP32_C3_DEVKITM_1 SOURCES checks_temperature_sketch.cpp
                           DEFINES LESSON_SENSOR_PIN=4)
    nivalo_virtual_program(nivalo_checks_temperature_never_read LIBRARY nivalo_virtual_esp32c3_production
                           PRESET NIVALO_PRESET_ESP32_C3_DEVKITM_1 SOURCES checks_temperature_sketch.cpp
                           DEFINES LESSON_BROKEN=3)
    nivalo_virtual_program(nivalo_checks_socket LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_socket_sketch.cpp)
    nivalo_virtual_program(nivalo_checks_bosch LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_bosch_sketch.cpp LINK nivalo_virtual_sensor_libraries)
    nivalo_virtual_program(nivalo_checks_call LIBRARY nivalo_virtual_esp32c3_production SOURCES checks_call_sketch.cpp)
    nivalo_virtual_program(nivalo_checks_write_before_mode LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_write_before_mode_sketch.cpp)
    # When things happen (checks_timing_sketch.cpp): setup() at 0, the file before the sketch at one moment, a busy
    # wait, a pin the file drives, a fade's interrupt, an exact value, a released open-drain pad; and the BME280's
    # filter.
    foreach(timing 1 2 3 4 5 6 7)
        nivalo_virtual_program(nivalo_checks_timing_${timing} LIBRARY nivalo_virtual_esp32c3_production
                               SOURCES checks_timing_sketch.cpp DEFINES TIMING=${timing})
    endforeach()
    # The sketch's own esp_timer (checks_timer_sketch.cpp): a periodic and a one-shot timer at their times, one
    # started again at once from its callback, which the callback limit ends, and a callback that waits.
    foreach(timer 1 2 3)
        nivalo_virtual_program(nivalo_checks_timer_${timer} LIBRARY nivalo_virtual_esp32c3_production
                               SOURCES checks_timer_sketch.cpp DEFINES TIMER=${timer})
    endforeach()
    nivalo_virtual_program(nivalo_checks_filter LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_filter_sketch.cpp LINK nivalo_virtual_sensor_libraries)
    # Each other sensor through its library's own example: the file's values over its ranges, a change that comes
    # while the sketch reads, and a sensor the file places elsewhere.
    foreach(part ina219 si7021 sht31 bh1750 ds18b20 dht22)
        nivalo_virtual_program(nivalo_checks_${part} LIBRARY nivalo_virtual_esp32c3_production
                               SOURCES checks_${part}_sketch.cpp LINK nivalo_virtual_sensor_libraries)
    endforeach()
    nivalo_virtual_program(nivalo_checks_ds18b20_early LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_ds18b20_sketch.cpp DEFINES DS18B20_EARLY=1 LINK nivalo_virtual_sensor_libraries)
    nivalo_virtual_program(nivalo_checks_bh1750_onetime LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_bh1750_sketch.cpp DEFINES BH1750_ONETIME=1 LINK nivalo_virtual_sensor_libraries)
    nivalo_virtual_program(nivalo_checks_bh1750_typical LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES checks_bh1750_sketch.cpp DEFINES BH1750_ONETIME=1 BH1750_TYPICAL=1
                           LINK nivalo_virtual_sensor_libraries)
    # Inputs while a virtual board runs (README, "Inputs"): the sensor models under several tasks while inputs change
    # them, and over the board channel under init (verify_inputs.py) the numbering, the pin rules and a restart that
    # keeps them.
    nivalo_virtual_program(nivalo_virtual_inputs_tasks LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_inputs_tasks.cpp LINK nivalo_virtual_sensor_libraries)
    add_test(NAME nivalo_virtual_inputs_tasks COMMAND nivalo_virtual_inputs_tasks)
    set_tests_properties(nivalo_virtual_inputs_tasks PROPERTIES
        ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET=;NIVALO_VIRTUAL_WIRING=${CMAKE_CURRENT_SOURCE_DIR}/inputs_tasks.txt"
        PASS_REGULAR_EXPRESSION "inputs tasks: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 60)
    nivalo_virtual_program(nivalo_virtual_inputs LIBRARY nivalo_virtual_esp32c3_production
                           SOURCES virtual_inputs_sketch.cpp LINK nivalo_virtual_sensor_libraries)
    if(Python3_FOUND)
        add_test(NAME nivalo_virtual_inputs
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_inputs.py" $<TARGET_FILE:nivalo-virtual-init>
                $<TARGET_FILE:nivalo_virtual_inputs> "${CMAKE_CURRENT_SOURCE_DIR}/inputs_wiring.txt")
        set_tests_properties(nivalo_virtual_inputs PROPERTIES
            PASS_REGULAR_EXPRESSION "inputs: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 90)
    endif()
    if(Python3_FOUND)
        add_test(NAME nivalo_checks_examples
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_checks_examples.py"
                $<TARGET_FILE:nivalo_checks_read_tool> "${CMAKE_CURRENT_SOURCE_DIR}/../../checks/examples.json")
        set_tests_properties(nivalo_checks_examples PROPERTIES
            PASS_REGULAR_EXPRESSION "checks examples: ok" FAIL_REGULAR_EXPRESSION "FAILED")
        foreach(run fan fan_broken_1 fan_broken_2 fan_broken_3 temperature temperature_threshold temperature_pin
                    temperature_never_read socket bosch call write_before_mode rounds no_sensor setup advance spin driven released
                    open_drain fade exact report_time filter long_word ina219 ina219_early ina219_address
                    si7021 si7021_heater sht31 sht31_heater bh1750 bh1750_early bh1750_onetime bh1750_typical ds18b20 ds18b20_early ds18b20_steps ds18b20_pin
                    dht22 dht22_early dht22_pin analog_sensor timer timer_limit timer_wait)
            add_test(NAME nivalo_checks_${run}
                COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_check_run.py"
                    $<TARGET_FILE_DIR:nivalo_checks_fan> "${CMAKE_CURRENT_SOURCE_DIR}/checks_runs.json" ${run})
            set_tests_properties(nivalo_checks_${run} PROPERTIES
                ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET="
                PASS_REGULAR_EXPRESSION "check run ${run}: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 60)
        endforeach()
        # In check mode init ends with the program: the check runs once, and init ends with its status.
        add_test(NAME nivalo_checks_init_ends
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_check_init.py"
                $<TARGET_FILE:nivalo-virtual-init> $<TARGET_FILE:nivalo_checks_timing_1> "${CMAKE_CURRENT_SOURCE_DIR}/checks_setup.txt")
        set_tests_properties(nivalo_checks_init_ends PROPERTIES
            ENVIRONMENT "NIVALO_VIRTUAL_BOARD_SOCKET="
            PASS_REGULAR_EXPRESSION "check init: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 60)
        # A board channel whose reader comes 3 s after the check is done still gets every result.
        add_test(NAME nivalo_checks_late_reader
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/verify_check_channel.py"
                $<TARGET_FILE:nivalo_checks_timing_1> "${CMAKE_CURRENT_SOURCE_DIR}/checks_setup.txt")
        set_tests_properties(nivalo_checks_late_reader PROPERTIES
            PASS_REGULAR_EXPRESSION "check channel: ok" FAIL_REGULAR_EXPRESSION "FAILED" TIMEOUT 60)
    endif()

    # The store's durability rules: it holds the SDK's boot counter and journal, so a restart must find exactly the
    # writes that succeeded.
    add_executable(nivalo_virtual_storage_tests test_virtual_storage.cpp
                   ../../virtual/core/src/Storage.cpp ../../virtual/core/src/WString.cpp)
    target_link_libraries(nivalo_virtual_storage_tests PRIVATE nivalo_virtual_esp32c3_production_settings)
    nivalo_virtual_dialect(nivalo_virtual_storage_tests)
    nivalo_warnings(nivalo_virtual_storage_tests)
    add_test(NAME nivalo_virtual_storage COMMAND nivalo_virtual_storage_tests)
    set_tests_properties(nivalo_virtual_storage PROPERTIES
        ENVIRONMENT "NIVALO_STORAGE_TEST_FOLDER=${CMAKE_CURRENT_BINARY_DIR}/virtual-storage")

    # Every other recipe this repository has a sketch for, compiled: Hello on the other chip targets, each chip target
    # with its kit's preset, and the Feather kit's legacy project (its board recipe, examples/Esp32Only). Off by
    # default, so CI stays under its 5 minutes; nivalo-platform's packaging check builds every template on every recipe.
    option(NIVALO_VIRTUAL_MATRIX "Compile every virtual recipe (README, \"Virtual board\")" OFF)
    if(NIVALO_VIRTUAL_MATRIX)
        set(hello ../../templates/platformio/src/main.cpp)
        foreach(chip esp32 esp32s2 esp32s3 esp32c6)
            nivalo_virtual_library(nivalo_virtual_${chip}_staging CHIP ${chip} ENVIRONMENT staging COMPILE_ONLY)
            nivalo_virtual_program(nivalo_virtual_hello_${chip} LIBRARY nivalo_virtual_${chip}_staging SOURCES ${hello})
        endforeach()
        nivalo_virtual_program(nivalo_virtual_hello_esp32_feather_preset LIBRARY nivalo_virtual_esp32_staging
                               SOURCES ${hello} PRESET NIVALO_PRESET_FEATHERESP32)
        nivalo_virtual_program(nivalo_virtual_hello_esp32s3_kit_preset LIBRARY nivalo_virtual_esp32s3_staging
                               SOURCES ${hello} PRESET NIVALO_PRESET_ESP32_S3_DEVKITC_1)
        nivalo_virtual_program(nivalo_virtual_hello_esp32c3_kit_preset LIBRARY nivalo_virtual_esp32c3_production
                               SOURCES ${hello} PRESET NIVALO_PRESET_ESP32_C3_DEVKITM_1)
        nivalo_virtual_program(nivalo_virtual_hello_esp32c6_kit_preset LIBRARY nivalo_virtual_esp32c6_staging
                               SOURCES ${hello} PRESET NIVALO_PRESET_ESP32_C6_DEVKITC_1)
        nivalo_virtual_library(nivalo_virtual_featheresp32_staging CHIP esp32 ENVIRONMENT staging
                               BOARD NIVALO_BOARD_FEATHER_ESP32 COMPILE_ONLY)
        nivalo_virtual_program(nivalo_virtual_feather_kit_hello LIBRARY nivalo_virtual_featheresp32_staging
                               SOURCES ../../examples/Esp32Only/src/main.cpp)
    endif()
endif()
