# SPDX-License-Identifier: Apache-2.0
#
# Size-first build settings for the Linux port, included before
# ports/posix is added, so they reach the agent, the tedge library, and
# the fetched mbedTLS alike:
#
#   CMAKE_BUILD_TYPE     MinSizeRel (-Os) when not set
#   sections             -ffunction-sections -fdata-sections, and
#                        --gc-sections when linking
#   TEDGE_LINUX_LTO      link-time optimization, where the compiler has it
#   TEDGE_LINUX_STRIP    link with -s (no symbols)
#   TEDGE_LINUX_STATIC   link with -static
#
# Each is a cache option, so -D on the command line still wins.

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING
    "Build type (MinSizeRel by default for the Linux port)" FORCE)
endif()

option(TEDGE_LINUX_LTO "Link-time optimization" OFF)
option(TEDGE_LINUX_STRIP "Strip the binary when linking (-s)" ON)
option(TEDGE_LINUX_STATIC "Link the binary statically (-static)" OFF)

# Every function and object in its own section, so the linker can drop
# what nothing uses. Directory-wide: ports/posix and mbedTLS are added
# below this directory and inherit it.
add_compile_options(-ffunction-sections -fdata-sections)
if(APPLE)
  # The macOS linker's name for it (a development build: see the README).
  add_link_options(LINKER:-dead_strip)
else()
  add_link_options(LINKER:--gc-sections)
endif()

if(TEDGE_LINUX_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _tedge_ipo OUTPUT _tedge_ipo_out LANGUAGES C)
  if(_tedge_ipo)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    message(STATUS "tiny-edge: link-time optimization on")
  else()
    message(NOTICE "tiny-edge: TEDGE_LINUX_LTO is on, but this compiler "
      "cannot do link-time optimization here; building without it")
  endif()
endif()

# The binary's own link options (the strip and static flags), applied to
# the tiny-edge target only: the tests stay as they are.
set(TEDGE_LINUX_BINARY_LINK_OPTIONS "")
if(TEDGE_LINUX_STRIP)
  if(APPLE)
    # ld64 ignores -s: drop the debug and local symbols instead.
    list(APPEND TEDGE_LINUX_BINARY_LINK_OPTIONS LINKER:-S,-x)
  else()
    list(APPEND TEDGE_LINUX_BINARY_LINK_OPTIONS -s)
  endif()
endif()
if(TEDGE_LINUX_STATIC)
  list(APPEND TEDGE_LINUX_BINARY_LINK_OPTIONS -static)
  include(CheckSymbolExists)
  check_symbol_exists(__GLIBC__ "features.h" TEDGE_LINUX_GLIBC)
  if(TEDGE_LINUX_GLIBC)
    message(WARNING "tiny-edge: TEDGE_LINUX_STATIC with glibc. A static "
      "glibc binary still loads glibc's NSS modules for name resolution "
      "(getaddrinfo), so it needs the same glibc version on the device. "
      "Build with musl (Alpine, or scripts/build-static.sh with zig) for a "
      "binary that runs anywhere.")
  endif()
endif()
