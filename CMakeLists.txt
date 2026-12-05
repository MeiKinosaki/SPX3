cmake_minimum_required(VERSION 3.20)
project(SPX3 VERSION 0.4.0 LANGUAGES CXX)

option(SPX3_BUILD_TESTS "Build SPX3 tests" ON)

if(WIN32)
  add_executable(spx3 WIN32 src/windows_ui.cpp)
  target_link_libraries(spx3 PRIVATE comctl32 comdlg32 shell32 ole32 windowscodecs winhttp psapi)
else()
  add_executable(spx3 src/main.cpp)
endif()

target_compile_features(spx3 PRIVATE cxx_std_17)

if(MSVC)
  target_compile_options(spx3 PRIVATE /W4 /permissive-)
else()
  target_compile_options(spx3 PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(SPX3_BUILD_TESTS)
  enable_testing()
  add_executable(spx3_smoke_test tests/smoke_test.cpp)
  target_compile_features(spx3_smoke_test PRIVATE cxx_std_17)
  target_include_directories(spx3_smoke_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME spx3_smoke_test COMMAND spx3_smoke_test)
endif()
