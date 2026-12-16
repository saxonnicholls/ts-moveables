# TSMoveables - Thread Safe Moveables
#
# Header-only. This produces the interface target snicholls::ts_moveables,
# builds the unit tests and demo when configured as the top-level project,
# and installs a find_package(ts_moveables) config.

cmake_minimum_required(VERSION 3.16)

project(ts_moveables
    VERSION 1.20.1
    DESCRIPTION "Thread Safe Moveable Objects - moveable wrappers for the immovable C++ synchronisation primitives"
    HOMEPAGE_URL "https://github.com/saxonnicholls/ts-moveables"
    LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# The library
add_library(ts_moveables INTERFACE)
add_library(snicholls::ts_moveables ALIAS ts_moveables)

target_compile_features(ts_moveables INTERFACE cxx_std_17)

# Headers are included as "ts_moveables.hpp" / "moveable_mutex.hpp" both from
# the source tree and from the installed include/ts_moveables directory
target_include_directories(ts_moveables INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/TSMoveables>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/ts_moveables>)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(ts_moveables INTERFACE Threads::Threads)

# snicholls-core: constexpr_for lives there. One copy of core per build: a consumer that added core first keeps its
# own (its pin is the version) and this one is skipped. Only core's include directory is taken, not the target, so
# ts-moveables stays usable from C++17 (core's constexpr_for.hpp is kept C++17-clean; the rest of core is C++20).
#
# TS_MOVEABLES_USE_INSTALLED_CORE takes an installed snicholls-core instead of third_party/core: for a package build
# (the vcpkg port builds a release archive, which has no submodules, against vcpkg's snicholls-core). Off by default:
# the family builds against its pinned submodule (STANDARDS section 2).
option(TS_MOVEABLES_USE_INSTALLED_CORE "Use an installed snicholls-core (find_package) rather than third_party/core" OFF)
if(NOT TARGET snicholls::core)
    if(TS_MOVEABLES_USE_INSTALLED_CORE)
        find_package(snicholls_core CONFIG REQUIRED)
    else()
        add_subdirectory(third_party/core EXCLUDE_FROM_ALL)
    endif()
endif()
set(TS_MOVEABLES_CORE_MINIMUM 0.36.0)   # also what the installed config asks find_dependency for
snicholls_core_require(${TS_MOVEABLES_CORE_MINIMUM})
# In the build tree: the include directory of whichever copy of core won. Installed: the package config finds the
# installed snicholls_core (find_dependency) and takes its include directory and its MSVC flags, but not its C++20
# requirement, so an installed ts-moveables needs an installed core and stays usable from C++17. Up to 1.20 the
# install copied one core header into its own tree, but the library includes 22 of them, so an installed
# ts-moveables could not compile ts_moveables.hpp; check.vcpkg now builds a consumer against the installed package.
get_property(TS_MOVEABLES_CORE_DIR GLOBAL PROPERTY SNICHOLLS_CORE_SOURCE_DIR)
if(EXISTS "${TS_MOVEABLES_CORE_DIR}/include/snicholls/core")
    target_include_directories(ts_moveables INTERFACE $<BUILD_INTERFACE:${TS_MOVEABLES_CORE_DIR}/include>)
else()
    # an installed core (its config records its own directory): its include directories, in the build tree only
    get_target_property(_ts_moveables_core_include snicholls::core INTERFACE_INCLUDE_DIRECTORIES)
    target_include_directories(ts_moveables INTERFACE $<BUILD_INTERFACE:${_ts_moveables_core_include}>)
endif()

# Some targets (notably Clang on AArch64 Linux) lower std::atomic operations
# such as is_lock_free() to libatomic calls instead of inlining them
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(ts_moveables INTERFACE atomic)
endif()

# Tests and demo - on by default only when this is the top-level project
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(TS_MOVEABLES_TOP_LEVEL ON)
else()
    set(TS_MOVEABLES_TOP_LEVEL OFF)
endif()

option(TS_MOVEABLES_BUILD_TESTS "Build the ts-moveables unit tests and demo" ${TS_MOVEABLES_TOP_LEVEL})

if(TS_MOVEABLES_BUILD_TESTS)
    enable_testing()

    add_executable(ts_moveables_tests
        tests/tests.cpp
        tests/tests_synchronized.cpp
        tests/tests_circular_buffer.cpp
        tests/tests_disruptor.cpp
        tests/tests_signal.cpp
        tests/tests_mpmc_queue.cpp
        tests/tests_queue_twins.cpp
        tests/tests_seqlock.cpp
        tests/tests_thread_pool.cpp
        tests/tests_parallel_for.cpp
        tests/tests_moveability.cpp
        tests/tests_tcp.cpp
        tests/tests_udp.cpp
        tests/tests_thread_placement.cpp
        tests/tests_message_transports.cpp
        tests/tests_latest_board.cpp
        tests/tests_event_loop.cpp
        tests/tests_http_server.cpp
        tests/tests_websocket.cpp
        tests/tests_ws_broadcast_hub.cpp
        tests/tests_intern_pool.cpp
        tests/tests_websocket_client.cpp
        tests/tests_ws_deflate.cpp
        tests/tests_logging.cpp
        tests/tests_http2.cpp
        tests/tests_global.cpp
        tests/tests_random.cpp
        tests/tests_hazard_pointer.cpp
        tests/tests_hazard_structures.cpp
        tests/tests_atomic_smart_ptr.cpp
        tests/tests_concurrent_table.cpp
        tests/tests_concurrent_tree.cpp
        tests/tests_instrument_tree.cpp
        tests/tests_tree_query.cpp
        tests/tests_tree_stream.cpp
        tests/tests_tree_view.cpp
        tests/tests_eventual.cpp
        tests/concepts/transport_delegate_test.cpp
        tests/concepts/hazard_reclamation_test.cpp
        tests/concepts/protocol_delegate_test.cpp
        tests/concepts/ws_extension_test.cpp
        tests/concepts/loop_clock_test.cpp
        tests/concepts/table_row_test.cpp
        tests/concepts/bounded_queue_test.cpp
        tests/interfaces/transport_delegate_test.cpp
        tests/interfaces/hazard_reclamation_test.cpp
        tests/interfaces/protocol_delegate_test.cpp
        tests/interfaces/ws_extension_test.cpp
        tests/interfaces/loop_clock_test.cpp
        tests/interfaces/table_row_test.cpp
        tests/interfaces/bounded_queue_test.cpp)
    target_link_libraries(ts_moveables_tests PRIVATE snicholls::ts_moveables)
    if(MSVC)
        # tests_eventual.cpp instantiates more templates than an object file's default section limit holds (C1128)
        target_compile_options(ts_moveables_tests PRIVATE /bigobj)
    endif()
    add_test(NAME unit_tests COMMAND ts_moveables_tests)

    add_executable(ts_moveables_demo TSMoveables/main.cpp)
    target_link_libraries(ts_moveables_demo PRIVATE snicholls::ts_moveables)

    add_executable(ts_moveables_bench benchmarks/bench.cpp)
    target_link_libraries(ts_moveables_bench PRIVATE snicholls::ts_moveables)
    target_compile_definitions(ts_moveables_bench PRIVATE NDEBUG)

    add_executable(ts_moveables_signal_slot_demo demos/signal_slot_demo.cpp)
    target_link_libraries(ts_moveables_signal_slot_demo PRIVATE snicholls::ts_moveables)
    target_compile_definitions(ts_moveables_signal_slot_demo PRIVATE NDEBUG)

    foreach(demo capture_replay_demo pcap_replay_demo taskflow_style_demo time_master_demo
                 http_server_demo webhook_ws_hub_demo replay_loop_demo drone_fleet_demo
                 bwt_dna_demo)
        add_executable(ts_moveables_${demo} demos/${demo}.cpp)
        target_link_libraries(ts_moveables_${demo} PRIVATE snicholls::ts_moveables)
        target_compile_definitions(ts_moveables_${demo} PRIVATE NDEBUG)
    endforeach()

    # Remote execution (demos/remote_compute): C++20 whatever the rest of the
    # build uses (class-type template parameters; the library stays C++17), and
    # POSIX sockets, so not on Windows. Its self-test runs the client and every
    # worker in one process over 127.0.0.1 - a CTest like any other.
    if(NOT WIN32)
        foreach(remote remote_compute_demo remote_compute_bench)
            add_executable(ts_moveables_${remote} demos/remote_compute/${remote}.cpp)
            target_link_libraries(ts_moveables_${remote} PRIVATE snicholls::ts_moveables)
            target_include_directories(ts_moveables_${remote} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/demos/remote_compute)
            target_compile_features(ts_moveables_${remote} PRIVATE cxx_std_20)
            set_target_properties(ts_moveables_${remote} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        endforeach()
        target_compile_definitions(ts_moveables_remote_compute_bench PRIVATE NDEBUG)
        add_test(NAME remote_compute_selftest COMMAND ts_moveables_remote_compute_demo selftest --no-lan)
        set_tests_properties(remote_compute_selftest PROPERTIES TIMEOUT 180)
    endif()

    # tooling (third_party/tooling, a test-only submodule pinned to a tag): ts_moveables.hpp and ts_http_server.hpp, the
    # single includes, are generated in the build tree and compiled on their own as C++17, and the CTest
    # check.single_include proves every header is in one or opted out, from tooling.conf
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tooling/cmake/SnichollsTooling.cmake)
        message(FATAL_ERROR "third_party/tooling is empty - run: git submodule update --init --recursive")
    endif()
    include(${CMAKE_CURRENT_SOURCE_DIR}/third_party/tooling/cmake/SnichollsTooling.cmake)
    if(MSVC)
        set(TS_MOVEABLES_SINGLE_INCLUDE_WARNINGS /W4)
    else()
        set(TS_MOVEABLES_SINGLE_INCLUDE_WARNINGS -Wall -Wextra -Wpedantic -Werror)
    endif()
    snicholls_single_include_check(ts_moveables_single_include CXX_STANDARD 17
        COMPILE_OPTIONS ${TS_MOVEABLES_SINGLE_INCLUDE_WARNINGS})
    snicholls_tooling_add_checks(SINGLE_INCLUDE)
    option(TS_MOVEABLES_VCPKG_CHECK "check.vcpkg: vcpkg installs ts-moveables from this tree and a consumer builds on it (fetches vcpkg once per machine)" ON)
    if(TS_MOVEABLES_VCPKG_CHECK)
        snicholls_tooling_add_checks(VCPKG)   # vcpkg/ports/ts-moveables, built from this tree, core from the registry
    endif()
endif()

# Install and export - headers live in subdirectories, so the tree is
# installed as a tree; consumers include "moveable/mutex.hpp" and friends
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/TSMoveables/"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ts_moveables
    FILES_MATCHING PATTERN "*.hpp")

install(TARGETS ts_moveables EXPORT ts_moveablesTargets)

install(EXPORT ts_moveablesTargets
    NAMESPACE snicholls::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ts_moveables)

configure_package_config_file(
    cmake/ts_moveablesConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ts_moveablesConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ts_moveables)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ts_moveablesConfigVersion.cmake
    COMPATIBILITY SameMajorVersion
    ARCH_INDEPENDENT)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/ts_moveablesConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/ts_moveablesConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ts_moveables)

# In Xcode (`make xcode`, or cmake -G Xcode) the headers are in the navigator, in their folders. An INTERFACE library
# has no sources of its own for a generator to show, so they are listed on a target that builds nothing. The list
# is read from the folders each time CMake runs, and the generated project runs CMake again when this file changes.
if(TS_MOVEABLES_TOP_LEVEL AND CMAKE_GENERATOR STREQUAL "Xcode")
    file(GLOB_RECURSE TS_MOVEABLES_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/TSMoveables/*.hpp")
    add_custom_target(ts_moveables_headers SOURCES ${TS_MOVEABLES_HEADERS})
    source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/TSMoveables" PREFIX "TSMoveables" FILES ${TS_MOVEABLES_HEADERS})
endif()

# One copy of snicholls-core per build. Only the top-level project asserts it, last, after everything has been added;
# a consumer that adds ts-moveables makes the same call at the end of its own CMakeLists.txt.
if(TS_MOVEABLES_TOP_LEVEL)
    snicholls_core_assert_single_version()
endif()
