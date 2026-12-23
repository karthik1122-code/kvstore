cmake_minimum_required(VERSION 3.16)
project(kvstore CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wpedantic)

add_library(kvstore src/store.cpp src/record.cpp)
target_include_directories(kvstore PUBLIC include)
target_link_libraries(kvstore PUBLIC pthread)

enable_testing()

add_executable(store_test tests/store_test.cpp)
target_link_libraries(store_test PRIVATE kvstore)
add_test(NAME store_test COMMAND store_test)

add_executable(compact_test tests/compact_test.cpp)
target_link_libraries(compact_test PRIVATE kvstore)
add_test(NAME compact_test COMMAND compact_test)

add_executable(crash_test tests/crash_test.cpp)
target_link_libraries(crash_test PRIVATE kvstore)
add_test(NAME crash_test COMMAND crash_test 20)

find_package(SQLite3)
add_executable(bench bench/bench.cpp)
target_link_libraries(bench PRIVATE kvstore)
if(SQLite3_FOUND)
  target_compile_definitions(bench PRIVATE KVSTORE_HAVE_SQLITE=1)
  target_link_libraries(bench PRIVATE SQLite::SQLite3)
else()
  message(STATUS "SQLite3 not found: the benchmark will skip the comparison")
endif()

add_executable(kv tools/kv.cpp)
target_link_libraries(kv PRIVATE kvstore)
