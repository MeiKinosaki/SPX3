cmake_minimum_required(VERSION 3.20)
project(SPX3 VERSION 0.9.0 LANGUAGES CXX)

include(GNUInstallDirs)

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
