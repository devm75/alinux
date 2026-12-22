cmake_minimum_required(VERSION 3.16)
project(alinux
  VERSION 0.1.0
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ALINUX_BUILD_TESTS "Build unit tests" OFF)
option(ALINUX_ENABLE_SANITIZERS "Enable address/undefined sanitizers" OFF)

set(ALINUX_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(ALINUX_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

# ---------------------------------------------------------------------------
# Core library: alinux_core
# ---------------------------------------------------------------------------
add_library(alinux_core STATIC
  ${ALINUX_SRC_DIR}/core_stub.cpp
  ${ALINUX_SRC_DIR}/container.cpp
  ${ALINUX_SRC_DIR}/binder.cpp
  ${ALINUX_SRC_DIR}/ashmem.cpp
  ${ALINUX_SRC_DIR}/package.cpp
  ${ALINUX_SRC_DIR}/runtime.cpp
)
target_include_directories(alinux_core PUBLIC
  ${ALINUX_INCLUDE_DIR}
)
target_compile_features(alinux_core PUBLIC cxx_std_17)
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
# Daemon executable
# ---------------------------------------------------------------------------
add_executable(alinuxd
  ${ALINUX_SRC_DIR}/main.cpp
)
target_link_libraries(alinuxd PRIVATE alinux_core)

# ---------------------------------------------------------------------------
# Host CLI tool (installs / launches APKs)
# ---------------------------------------------------------------------------
add_executable(alinux-install
  tools/alinux-install.cpp
)
target_link_libraries(alinux-install PRIVATE alinux_core)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(ALINUX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

install(TARGETS alinuxd alinux-install RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
