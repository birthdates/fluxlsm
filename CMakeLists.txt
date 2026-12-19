cmake_minimum_required(VERSION 3.16)
project(fluxlsm VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /O2 /EHsc)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -O2)
endif()

find_package(Threads REQUIRED)

set(CORE_SOURCES
    src/crc32.cpp
    src/hlc.cpp
    src/wal.cpp
    src/sstable.cpp
    src/merkle.cpp
    src/lsm_engine.cpp
    src/cluster.cpp
    src/config.cpp
    src/script.cpp
    src/tui.cpp
)

add_library(fluxlsm_core STATIC ${CORE_SOURCES})
target_include_directories(fluxlsm_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(fluxlsm_core PUBLIC Threads::Threads)

add_executable(fluxlsm src/main.cpp)
target_link_libraries(fluxlsm PRIVATE fluxlsm_core)

enable_testing()
add_executable(fluxlsm_tests tests/test_main.cpp)
target_link_libraries(fluxlsm_tests PRIVATE fluxlsm_core)
add_test(NAME fluxlsm_unit_tests COMMAND fluxlsm_tests)

add_executable(fluxlsm_bench bench/bench_main.cpp)
target_link_libraries(fluxlsm_bench PRIVATE fluxlsm_core)
