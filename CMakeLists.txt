cmake_minimum_required(VERSION 3.20)
project(orderbook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# e.g. -DOB_SANITIZE=address,undefined  (applies to tests only)
set(OB_SANITIZE "" CACHE STRING "Sanitizers for test targets")

set(OB_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast)
set(OB_SOURCES src/pool.cpp src/order_book.cpp src/matching_engine.cpp src/format.cpp)

function(ob_library name)
  add_library(${name} STATIC ${OB_SOURCES})
  target_include_directories(${name} PUBLIC include)
  target_compile_options(${name} PRIVATE ${OB_WARNINGS})
endfunction()

# Optimized core library, and the std-container baseline used for comparison.
ob_library(obcore)
ob_library(obcore_baseline)
target_compile_definitions(obcore_baseline PUBLIC OB_BASELINE)

# Separate copy of the core for sanitized test builds.
ob_library(obcore_test)
if(OB_SANITIZE)
  target_compile_options(obcore_test PUBLIC -fsanitize=${OB_SANITIZE} -fno-omit-frame-pointer
                                            -fno-sanitize-recover=all)
  target_link_options(obcore_test PUBLIC -fsanitize=${OB_SANITIZE})
endif()

add_executable(unit_tests tests/test_main.cpp tests/test_pool.cpp tests/test_id_map.cpp
                          tests/test_matching.cpp tests/test_balances.cpp)
target_link_libraries(unit_tests PRIVATE obcore_test)
target_compile_options(unit_tests PRIVATE ${OB_WARNINGS})

add_executable(stress_test tests/stress_test.cpp)
target_link_libraries(stress_test PRIVATE obcore_test)
target_compile_options(stress_test PRIVATE ${OB_WARNINGS})

add_executable(bench bench/bench.cpp)
target_link_libraries(bench PRIVATE obcore)
target_compile_options(bench PRIVATE ${OB_WARNINGS})

add_executable(bench_baseline bench/bench.cpp)
target_link_libraries(bench_baseline PRIVATE obcore_baseline)
target_compile_options(bench_baseline PRIVATE ${OB_WARNINGS})

add_executable(replay tools/replay.cpp)
target_link_libraries(replay PRIVATE obcore)
target_compile_options(replay PRIVATE ${OB_WARNINGS})

enable_testing()
add_test(NAME unit_tests COMMAND unit_tests)
add_test(NAME stress_test COMMAND stress_test --diff-ops 100000 --big-ops 500000)
add_test(NAME demo COMMAND replay ${CMAKE_CURRENT_SOURCE_DIR}/examples/demo.txt)
