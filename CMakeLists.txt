cmake_minimum_required(VERSION 3.16)
project(alinux
  VERSION 0.2.0
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ALINUX_BUILD_TESTS "Build unit tests" ON)
option(ALINUX_ENABLE_SANITIZERS "Enable address/undefined sanitizers" OFF)

set(ALINUX_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(ALINUX_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

# ---------------------------------------------------------------------------
# Core library: alinux_core
#
#   axml.cpp      Android binary XML (AndroidManifest.xml) reader
#   apk.cpp       ZIP reader, APK parsing, extraction, signatures
#   proc.cpp      child process execution (no shell)
#   backends.cpp  Android runtimes: Waydroid / emulator / Anbox / native
#   registry.cpp  installed-app index
#   container/binder/ashmem/runtime.cpp  experimental native runtime pieces
# ---------------------------------------------------------------------------
add_library(alinux_core STATIC
  ${ALINUX_SRC_DIR}/core_stub.cpp
  ${ALINUX_SRC_DIR}/axml.cpp
  ${ALINUX_SRC_DIR}/arsc.cpp
  ${ALINUX_SRC_DIR}/apk.cpp
  ${ALINUX_SRC_DIR}/proc.cpp
  ${ALINUX_SRC_DIR}/registry.cpp
  ${ALINUX_SRC_DIR}/desktop.cpp
  ${ALINUX_SRC_DIR}/backends.cpp
  ${ALINUX_SRC_DIR}/container.cpp
  ${ALINUX_SRC_DIR}/binder.cpp
  ${ALINUX_SRC_DIR}/ashmem.cpp
  ${ALINUX_SRC_DIR}/runtime.cpp
)
target_include_directories(alinux_core PUBLIC ${ALINUX_INCLUDE_DIR})
target_include_directories(alinux_core PRIVATE ${ALINUX_SRC_DIR})
target_compile_features(alinux_core PUBLIC cxx_std_17)
target_compile_options(alinux_core PRIVATE -Wall -Wextra)

find_package(ZLIB)
if(ZLIB_FOUND)
  target_link_libraries(alinux_core PUBLIC ZLIB::ZLIB)
else()
  target_link_libraries(alinux_core PUBLIC z)
endif()

if(ALINUX_ENABLE_SANITIZERS)
  target_compile_options(alinux_core INTERFACE -fsanitize=address -fsanitize=undefined)
  target_link_options(alinux_core INTERFACE -fsanitize=address -fsanitize=undefined)
endif()

# ---------------------------------------------------------------------------
# User facing CLI
# ---------------------------------------------------------------------------
add_executable(alinux ${ALINUX_SRC_DIR}/cli.cpp)
target_link_libraries(alinux PRIVATE alinux_core)
target_compile_options(alinux PRIVATE -Wall -Wextra)

# Same program under the daemon name used by the original skeleton.
add_executable(alinuxd ${ALINUX_SRC_DIR}/cli.cpp)
target_link_libraries(alinuxd PRIVATE alinux_core)
target_compile_options(alinuxd PRIVATE -Wall -Wextra)

# Compatibility wrapper: `alinux-install file.apk` == `alinux install file.apk`
add_executable(alinux-install tools/alinux-install.cpp)
target_link_libraries(alinux-install PRIVATE alinux_core)
target_compile_options(alinux-install PRIVATE -Wall -Wextra)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(ALINUX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS alinux alinuxd alinux-install RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
install(PROGRAMS scripts/alinux-setup DESTINATION bin)
