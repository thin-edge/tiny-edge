# SPDX-License-Identifier: Apache-2.0
#
# Toolchain file for cross builds with zig cc, which brings clang, lld,
# and musl for every target in one download:
#
#   cmake -S ports/linux -B build \
#     -DCMAKE_TOOLCHAIN_FILE=ports/linux/cmake/zig.cmake \
#     -DTEDGE_ZIG_TARGET=aarch64-linux-musl -DTEDGE_LINUX_STATIC=ON
#
#   TEDGE_ZIG_TARGET   zig's target triple (required)
#   TEDGE_ZIG_CPU      -mcpu value, such as generic+v7a (optional)
#   TEDGE_ZIG_FLAGS    more compiler flags, such as -msoft-float (optional)
#   ZIG                the zig program (default: zig on the PATH)
#
# scripts/build-static.sh sets these per target. CMake wants one program
# as the compiler, so this file writes small cc, ar, and ranlib wrapper
# scripts for "zig cc -target ...", "zig ar", and "zig ranlib".

set(CMAKE_SYSTEM_NAME Linux)

# The try_compile() projects CMake runs (the compiler checks, and
# check_ipo_supported() for TEDGE_LINUX_LTO) read this file again. They get
# the variables through CMAKE_TRY_COMPILE_PLATFORM_VARIABLES, or else
# through the environment, which stays set for the whole CMake run.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES
  TEDGE_ZIG_TARGET TEDGE_ZIG_CPU TEDGE_ZIG_FLAGS ZIG)
foreach(_var TEDGE_ZIG_TARGET TEDGE_ZIG_CPU TEDGE_ZIG_FLAGS ZIG)
  if(DEFINED ${_var})
    set(ENV{${_var}} "${${_var}}")
  elseif(DEFINED ENV{${_var}})
    set(${_var} "$ENV{${_var}}")
  endif()
endforeach()

if(NOT TEDGE_ZIG_TARGET)
  message(FATAL_ERROR "zig.cmake needs TEDGE_ZIG_TARGET, for example "
    "-DTEDGE_ZIG_TARGET=aarch64-linux-musl")
endif()
if(NOT ZIG)
  find_program(ZIG zig REQUIRED)
endif()

string(REGEX MATCH "^[^-]+" _arch "${TEDGE_ZIG_TARGET}")
if(_arch STREQUAL "arm")
  set(CMAKE_SYSTEM_PROCESSOR arm)
else()
  set(CMAKE_SYSTEM_PROCESSOR ${_arch})
endif()

set(_flags "-target ${TEDGE_ZIG_TARGET}")
if(TEDGE_ZIG_CPU)
  string(APPEND _flags " -mcpu=${TEDGE_ZIG_CPU}")
endif()
if(TEDGE_ZIG_FLAGS)
  string(APPEND _flags " ${TEDGE_ZIG_FLAGS}")
endif()

set(_dir ${CMAKE_BINARY_DIR}/zig-wrappers)
file(MAKE_DIRECTORY ${_dir})
# The wrappers are written only when their text changes, so CMake does
# not see a new compiler on each run.
file(CONFIGURE OUTPUT ${_dir}/cc CONTENT
  "#!/bin/sh\nexec \"${ZIG}\" cc ${_flags} \"$@\"\n" @ONLY)
file(CONFIGURE OUTPUT ${_dir}/ar CONTENT
  "#!/bin/sh\nexec \"${ZIG}\" ar \"$@\"\n" @ONLY)
file(CONFIGURE OUTPUT ${_dir}/ranlib CONTENT
  "#!/bin/sh\nexec \"${ZIG}\" ranlib \"$@\"\n" @ONLY)
file(CHMOD ${_dir}/cc ${_dir}/ar ${_dir}/ranlib PERMISSIONS
  OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
  WORLD_READ WORLD_EXECUTE)

set(CMAKE_C_COMPILER ${_dir}/cc)
set(CMAKE_AR ${_dir}/ar CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB ${_dir}/ranlib CACHE FILEPATH "" FORCE)
# The archiver for link-time optimization (TEDGE_LINUX_LTO): zig's knows
# LLVM bitcode.
set(CMAKE_C_COMPILER_AR ${_dir}/ar CACHE FILEPATH "" FORCE)
set(CMAKE_C_COMPILER_RANLIB ${_dir}/ranlib CACHE FILEPATH "" FORCE)

# Nothing from the build machine.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
