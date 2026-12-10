cmake_minimum_required(VERSION 3.16)

project(TropiTSDB VERSION 0.5.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TT_BUILD_TESTS "Build the test suite" ON)
option(TT_BUILD_TOOLS "Build ttsdbd and ttsdb" ON)
option(TT_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /EHsc /bigobj)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601 NOMINMAX)
  if(TT_WARNINGS_AS_ERRORS)
    add_compile_options(/WX)
  endif()
else()
  add_compile_options(-Wall -Wextra -Wpedantic -Wno-unused-parameter)
  if(TT_WARNINGS_AS_ERRORS)
    add_compile_options(-Werror)
  endif()
  if(TT_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  endif()
endif()

add_library(tt_core STATIC
  src/core/config.cpp
  src/core/http.cpp
  src/core/json.cpp
  src/core/log.cpp
  src/core/strings.cpp)
target_include_directories(tt_core PUBLIC src)
target_link_libraries(tt_core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(tt_core PUBLIC ws2_32)
endif()

add_library(tt_domain STATIC
  src/model/labels.cpp
  src/chunk/chunk.cpp
  src/storage/head.cpp
  src/storage/wal.cpp
  src/storage/block.cpp
  src/storage/storage.cpp
  src/ingest/ingest.cpp
  src/promql/parser.cpp
  src/promql/eval.cpp)
target_link_libraries(tt_domain PUBLIC tt_core)

add_library(tt_api STATIC src/server/api.cpp)
target_link_libraries(tt_api PUBLIC tt_domain)

if(TT_BUILD_TOOLS)
  add_executable(ttsdbd tools/ttsdbd/main.cpp)
  target_link_libraries(ttsdbd PRIVATE tt_api)
  add_executable(ttsdb tools/ttsdb/main.cpp)
  target_link_libraries(ttsdb PRIVATE tt_api)
  install(TARGETS ttsdbd ttsdb RUNTIME DESTINATION bin)
endif()

if(TT_BUILD_TESTS)
  enable_testing()
  set(TT_TEST_SOURCES
    tests/main.cpp
    tests/test_core.cpp
    tests/test_model.cpp
    tests/test_chunk.cpp
    tests/test_storage.cpp
    tests/test_ingest.cpp
    tests/test_promql.cpp
    tests/test_api.cpp)
  add_executable(tt_tests ${TT_TEST_SOURCES})
  target_link_libraries(tt_tests PRIVATE tt_api)
  target_include_directories(tt_tests PRIVATE tests)
  foreach(suite core model chunk storage ingest promql api)
    add_test(NAME ${suite} COMMAND tt_tests --suite ${suite})
  endforeach()
endif()
