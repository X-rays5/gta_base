#
# asjit_fuzz - structural differential fuzzing for the translator.
#
# The generator builds typed AngelScript programs from a seed; each program is built and run twice on
# engines differing only in whether the JIT is attached, under several engine/translator configurations,
# and the outputs, execution results, exceptions and line-callback counts are compared. A mismatch,
# crash or compile failure is a failure.
#
# Kept separate from the gtest suite so that the same core can be driven by the bounded test cases in
# asjit_test and by long standalone sweeps through asjit_fuzz.
#
cmake_minimum_required(VERSION 3.16)
project(asjit_fuzz LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

add_library(asjit_fuzzer STATIC
        src/script_fuzzer.hpp
        src/script_fuzzer.cpp
)
add_library(base::asjit_fuzzer ALIAS asjit_fuzzer)

target_link_libraries(asjit_fuzzer PUBLIC base::asjit_support)

target_include_directories(asjit_fuzzer
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)

add_executable(asjit_fuzz src/main.cpp)
target_link_libraries(asjit_fuzz PRIVATE base::asjit_fuzzer)

set_property(TARGET asjit_fuzzer PROPERTY COMPILE_WARNING_AS_ERROR ON)
set_property(TARGET asjit_fuzz PROPERTY COMPILE_WARNING_AS_ERROR ON)
target_compile_options(asjit_fuzzer PRIVATE /bigobj /diagnostics:caret /W4 /permissive- /WX)
target_compile_options(asjit_fuzz PRIVATE /bigobj /diagnostics:caret /W4 /permissive- /WX)
target_compile_definitions(asjit_fuzzer PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_definitions(asjit_fuzz PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
