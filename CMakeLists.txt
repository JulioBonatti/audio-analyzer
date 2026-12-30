cmake_minimum_required(VERSION 3.16)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

project(AudioAnalyzer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(audio_info STATIC src/audio_info.cpp)
target_include_directories(audio_info PUBLIC src)
target_compile_options(audio_info PUBLIC -Wall -Wextra)

if(WIN32)
  enable_language(RC)
  add_executable(AudioAnalyzer WIN32 src/main.cpp src/app.rc)
  target_compile_definitions(AudioAnalyzer PRIVATE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
  target_link_libraries(AudioAnalyzer PRIVATE audio_info comctl32 ole32 uuid shlwapi)
  # Single self-contained executable: no compiler DLLs needed next to it.
  target_link_options(AudioAnalyzer PRIVATE -municode -static -s)
else()
  # The parsers are portable, so their tests run natively on Linux.
  enable_testing()
  add_executable(probe tests/probe.cpp)
  target_link_libraries(probe PRIVATE audio_info)
  add_test(NAME sample_rates COMMAND ${CMAKE_SOURCE_DIR}/tests/run.sh $<TARGET_FILE:probe>)
endif()
