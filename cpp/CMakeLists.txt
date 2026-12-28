cmake_minimum_required(VERSION 3.16)
project(dante_control_cpp VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DANTE_WITH_ACTIVATOR_MODULES "Auto-detect and link official CLI Dante Activator open-source libraries" ON)

find_package(Threads REQUIRED)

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
target_link_libraries(dante_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

if(DANTE_WITH_ACTIVATOR_MODULES)
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_OPENSSL)
        target_link_libraries(dante_core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
    endif()

    find_package(CURL QUIET)
    if(CURL_FOUND)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_CURL)
        target_link_libraries(dante_core PUBLIC CURL::libcurl)
    endif()

    find_package(ZLIB QUIET)
    if(ZLIB_FOUND)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_ZLIB)
        target_link_libraries(dante_core PUBLIC ZLIB::ZLIB)
    endif()

    find_package(Boost QUIET)
    if(Boost_FOUND)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_BOOST)
        target_include_directories(dante_core PUBLIC ${Boost_INCLUDE_DIRS})
    endif()

    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(JANSSON QUIET jansson)
        if(JANSSON_FOUND)
            target_compile_definitions(dante_core PUBLIC DANTE_HAVE_JANSSON)
            target_include_directories(dante_core PUBLIC ${JANSSON_INCLUDE_DIRS})
            target_link_libraries(dante_core PUBLIC ${JANSSON_LIBRARIES})
        endif()

        pkg_check_modules(JSONCPP QUIET jsoncpp)
        if(JSONCPP_FOUND)
            target_compile_definitions(dante_core PUBLIC DANTE_HAVE_JSONCPP)
            target_include_directories(dante_core PUBLIC ${JSONCPP_INCLUDE_DIRS})
            target_link_libraries(dante_core PUBLIC ${JSONCPP_LIBRARIES})
        endif()

        pkg_check_modules(SODIUM QUIET libsodium)
        if(SODIUM_FOUND)
            target_compile_definitions(dante_core PUBLIC DANTE_HAVE_LIBSODIUM)
            target_include_directories(dante_core PUBLIC ${SODIUM_INCLUDE_DIRS})
            target_link_libraries(dante_core PUBLIC ${SODIUM_LIBRARIES})
        endif()

        pkg_check_modules(DNSSD QUIET avahi-compat-libdnssd)
        if(DNSSD_FOUND)
            target_compile_definitions(dante_core PUBLIC DANTE_HAVE_DNSSD)
            target_include_directories(dante_core PUBLIC ${DNSSD_INCLUDE_DIRS})
            target_link_libraries(dante_core PUBLIC ${DNSSD_LIBRARIES})
        endif()
    endif()

    find_path(ASIO_INCLUDE_DIR asio.hpp)
    if(ASIO_INCLUDE_DIR)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_ASIO ASIO_STANDALONE)
        target_include_directories(dante_core PUBLIC ${ASIO_INCLUDE_DIR})
    endif()

    find_path(WEBSOCKETPP_INCLUDE_DIR websocketpp/version.hpp)
    if(WEBSOCKETPP_INCLUDE_DIR)
        target_compile_definitions(dante_core PUBLIC DANTE_HAVE_WEBSOCKETPP)
        target_include_directories(dante_core PUBLIC ${WEBSOCKETPP_INCLUDE_DIR})
    endif()
endif()

if(WIN32)
    target_link_libraries(dante_core PUBLIC ws2_32 iphlpapi)
    target_compile_definitions(dante_core PUBLIC _WIN32_WINNT=0x0601 NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(MSVC)
    target_compile_options(dante_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(dante_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(dante_control_linux src/main_controller.cpp)
target_link_libraries(dante_control_linux PRIVATE dante_core)

add_executable(aes67_vsoundcard src/main_vsoundcard.cpp)
target_link_libraries(aes67_vsoundcard PRIVATE dante_core)

enable_testing()
add_executable(dante_tests tests/test_main.cpp)
target_link_libraries(dante_tests PRIVATE dante_core)
add_test(NAME dante_unit_and_loopback_tests COMMAND dante_tests)
