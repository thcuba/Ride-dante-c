cmake_minimum_required(VERSION 3.16)
project(dante_control_cpp VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Official CLI Dante Activator (Linux x86_64) profile:
# all 10 modules are built from the pinned upstream sources listed in
# scripts/build-activator-deps.sh (SHA-256 verified) and linked statically.
# There is no system-library auto-detection, dlopen or built-in fallback.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    message(FATAL_ERROR "Il profilo CLI Dante Activator richiede Linux x86_64 (rilevato ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}).")
endif()

option(DANTE_BUILD_DEPS "Build the 10 pinned activator dependencies from source during configure" ON)
set(DANTE_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/.deps" CACHE PATH "Directory holding tarballs, work dirs and the install prefix")
set(DANTE_DEPS_PREFIX "${DANTE_DEPS_DIR}/prefix" CACHE PATH "Install prefix of the pinned activator dependencies")

find_package(Threads REQUIRED)
find_program(BASH_PROGRAM bash REQUIRED)

if(DANTE_BUILD_DEPS)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
                "DEPS_DIR=${DANTE_DEPS_DIR}"
                "DEPS_PREFIX=${DANTE_DEPS_PREFIX}"
                "${BASH_PROGRAM}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/build-activator-deps.sh"
        RESULT_VARIABLE DANTE_DEPS_RESULT
    )
    if(NOT DANTE_DEPS_RESULT EQUAL 0)
        message(FATAL_ERROR "Build delle dipendenze pinned fallita (scripts/build-activator-deps.sh).")
    endif()
endif()

set(DANTE_DEPS_LIBS
    "${DANTE_DEPS_PREFIX}/lib/libcurl.a"
    "${DANTE_DEPS_PREFIX}/lib/libssl.a"
    "${DANTE_DEPS_PREFIX}/lib/libcrypto.a"
    "${DANTE_DEPS_PREFIX}/lib/libz.a"
    "${DANTE_DEPS_PREFIX}/lib/libjsoncpp.a"
    "${DANTE_DEPS_PREFIX}/lib/libjansson.a"
    "${DANTE_DEPS_PREFIX}/lib/libsodium.a"
    "${DANTE_DEPS_PREFIX}/lib/libmdnsresponder_embedded.a"
)
foreach(lib IN LISTS DANTE_DEPS_LIBS)
    if(NOT EXISTS "${lib}")
        message(FATAL_ERROR "Libreria pinned mancante: ${lib}. Esegui scripts/build-activator-deps.sh (o abilita DANTE_BUILD_DEPS).")
    endif()
endforeach()

add_library(dante_core STATIC
    src/json.cpp
    src/platform.cpp
    src/udp_socket.cpp
    src/wire.cpp
    src/subnet_scanner.cpp
    src/engine.cpp
    src/update.cpp
    src/activator_modules.cpp
    src/audio_bridge.cpp
    src/aes67_engine.cpp
    src/vsoundcard_service.cpp
    src/dante_service.cpp
    src/http_server.cpp
    src/api_handlers.cpp
)

target_include_directories(dante_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(dante_core SYSTEM PUBLIC "${DANTE_DEPS_PREFIX}/include")

target_compile_definitions(dante_core PUBLIC
    DANTE_HAVE_ASIO
    DANTE_HAVE_BOOST
    DANTE_HAVE_CURL
    DANTE_HAVE_JANSSON
    DANTE_HAVE_JSONCPP
    DANTE_HAVE_LIBSODIUM
    DANTE_HAVE_DNSSD
    DANTE_HAVE_OPENSSL
    DANTE_HAVE_WEBSOCKETPP
    DANTE_HAVE_ZLIB
    ASIO_ENABLE_BOOST
    ASIO_DISABLE_BOOST_CHRONO
    CURL_STATICLIB
    DANTE_MDNSRESPONDER_VERSION="379.27.1"
)

target_link_libraries(dante_core PUBLIC
    Threads::Threads
    -Wl,--start-group
    ${DANTE_DEPS_LIBS}
    -Wl,--end-group
    ${CMAKE_DL_LIBS}
)

target_compile_options(dante_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(dante_control_linux src/main_controller.cpp)
target_link_libraries(dante_control_linux PRIVATE dante_core)

add_executable(aes67_vsoundcard src/main_vsoundcard.cpp)
target_link_libraries(aes67_vsoundcard PRIVATE dante_core)

enable_testing()
add_executable(dante_tests tests/test_main.cpp)
target_link_libraries(dante_tests PRIVATE dante_core)
add_test(NAME dante_unit_and_loopback_tests COMMAND dante_tests)
