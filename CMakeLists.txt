cmake_minimum_required(VERSION 3.20)
project(SPX3 VERSION 0.9.0 LANGUAGES CXX)

include(GNUInstallDirs)

option(SPX3_BUILD_TESTS "Build SPX3 tests" ON)
option(SPX3_LOW_MEMORY_DEFAULT "Use conservative defaults for PCs with 4 GiB RAM or less" ON)

if(WIN32)
  add_executable(spx3 WIN32 src/windows_ui.cpp)
  target_link_libraries(spx3 PRIVATE comctl32 comdlg32 shell32 ole32 windowscodecs winhttp psapi)
else()
  add_executable(spx3 src/main.cpp)
endif()

target_compile_features(spx3 PRIVATE cxx_std_17)

if(MSVC)
  target_compile_options(spx3 PRIVATE /W4 /permissive-)
  # x64 MSVC uses the architectural baseline (SSE2); do not enable /arch:AVX or /arch:AVX2.
  if(SPX3_LOW_MEMORY_DEFAULT)
    target_compile_options(spx3 PRIVATE $<$<CONFIG:Release>:/O1>)
  endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(spx3 PRIVATE -Wall -Wextra -Wpedantic)
  if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    # Explicit generic x86-64 baseline: no AVX/AVX2 or host-specific ISA dispatch.
    target_compile_options(spx3 PRIVATE -march=x86-64 -mtune=generic)
  endif()
  if(SPX3_LOW_MEMORY_DEFAULT)
    target_compile_options(spx3 PRIVATE $<$<CONFIG:Release>:-Os>)
  endif()
endif()

if(SPX3_LOW_MEMORY_DEFAULT)
  target_compile_definitions(spx3 PRIVATE SPX3_LOW_MEMORY_DEFAULT=1)
endif()

install(TARGETS spx3
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  BUNDLE DESTINATION .
)

if(SPX3_BUILD_TESTS)
  enable_testing()
  add_executable(spx3_smoke_test tests/smoke_test.cpp)
  target_compile_features(spx3_smoke_test PRIVATE cxx_std_17)
  target_include_directories(spx3_smoke_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME spx3_smoke_test COMMAND spx3_smoke_test)
endif()

set(CPACK_PACKAGE_NAME "SPX3")
set(CPACK_PACKAGE_VENDOR "MeiKinosaki")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Experimental PlayStation 3 emulator")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_CONTACT "https://github.com/MeiKinosaki/SPX3")
set(CPACK_PACKAGE_FILE_NAME "SPX3-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
if(WIN32)
  set(CPACK_GENERATOR "ZIP")
elseif(APPLE)
  set(CPACK_GENERATOR "TGZ")
else()
  set(CPACK_GENERATOR "TGZ;DEB")
  set(CPACK_DEBIAN_PACKAGE_MAINTAINER "MeiKinosaki")
  set(CPACK_DEBIAN_PACKAGE_SECTION "games")
  if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
  elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "arm64")
  else()
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE ${CMAKE_SYSTEM_PROCESSOR})
  endif()
endif()
include(CPack)
