# SPDX-License-Identifier: Apache-2.0
#
# Linux port of tiny-edge: the POSIX port's client library, with a
# firmware backend through commands, and the tiny-edge daemon.
#
#   cmake -S ports/linux -B build -DCMAKE_INSTALL_PREFIX=/usr
#   cmake --build build
#   ctest --test-dir build
#   cmake --install build
#
# The build is size-first (cmake/size.cmake): MinSizeRel, unused sections
# dropped, the binary stripped. TEDGE_LINUX_STATIC=ON links it statically;
# scripts/build-static.sh cross-builds static musl binaries with zig.
#
# The tedge library is built by ports/posix/CMakeLists.txt, with this
# port's sources compiled into it (TEDGE_POSIX_EXTRA_SOURCES). An
# application other than the agent can link tedge::tedge and use
# <tedge/linux.h>.

cmake_minimum_required(VERSION 3.20)
project(tiny_edge_linux LANGUAGES C)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  # For trying the agent on a Mac and developing it there: devices run
  # Linux. /proc, /sys, and abstract socket addresses have macOS
  # stand-ins (see the README's "On macOS").
  message(STATUS "tiny-edge: a macOS build, for development; devices run "
    "Linux")
  if(TEDGE_LINUX_STATIC)
    message(FATAL_ERROR "TEDGE_LINUX_STATIC: macOS has no static binaries")
  endif()
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "ports/linux builds for Linux (and macOS, for "
    "development) only (this is ${CMAKE_SYSTEM_NAME}). On other POSIX "
    "systems, use ports/posix; to build for Linux from here, cross-compile "
    "with a Linux toolchain.")
endif()

get_filename_component(TEDGE_ROOT ${CMAKE_CURRENT_LIST_DIR}/../.. ABSOLUTE)
file(STRINGS ${TEDGE_ROOT}/VERSION TEDGE_VERSION LIMIT_COUNT 1)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(_top ON)
else()
  set(_top OFF)
endif()
option(TEDGE_LINUX_TESTS "Build the port's tests (ctest)" ${_top})

include(cmake/defaults.cmake)
include(cmake/size.cmake)

# The POSIX port, with this port's library sources compiled in.
set(TEDGE_POSIX_SAMPLES OFF CACHE BOOL "Build the POSIX samples")
set(TEDGE_POSIX_TESTS OFF CACHE BOOL "Build the POSIX port's tests")
set(TEDGE_POSIX_FIRMWARE_BACKEND ON CACHE BOOL
  "This port supplies firmware.h" FORCE)
set(TEDGE_POSIX_EXTRA_SOURCES
  ${CMAKE_CURRENT_LIST_DIR}/src/tedge_linux_cmd.c
  ${CMAKE_CURRENT_LIST_DIR}/src/tedge_fw_state.c
  ${CMAKE_CURRENT_LIST_DIR}/src/tedge_port_fw.c
  ${CMAKE_CURRENT_LIST_DIR}/src/tedge_fw_proxy.c
  CACHE STRING "The Linux port's library sources" FORCE)
set(TEDGE_POSIX_EXTRA_INCLUDE_DIRS ${CMAKE_CURRENT_LIST_DIR}/include
  CACHE STRING "The Linux port's public headers" FORCE)
add_subdirectory(${TEDGE_ROOT}/ports/posix posix)

# A fetched mbedTLS is part of the binary, not of the install: keep its
# headers and libraries out of "cmake --install", and build only what the
# client links.
include(FetchContent)
FetchContent_GetProperties(mbedtls)
if(mbedtls_POPULATED)
  set_property(DIRECTORY ${mbedtls_SOURCE_DIR} PROPERTY EXCLUDE_FROM_ALL ON)
endif()

# Alpine's GCC turns on _FORTIFY_SOURCE in optimized builds, and its
# fortify-headers stop mbedTLS's strict C99 sources with "PATH_MAX unset".
# With GCC on a C library other than glibc, mbedTLS is built without it;
# the client's own code keeps it.
function(tedge_linux_unfortify dir)
  get_property(_targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t ${_targets})
    get_target_property(_type ${_t} TYPE)
    if(_type MATCHES "^(STATIC_LIBRARY|OBJECT_LIBRARY|SHARED_LIBRARY|EXECUTABLE)$")
      target_compile_options(${_t} PRIVATE -U_FORTIFY_SOURCE)
    endif()
  endforeach()
  get_property(_subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
  foreach(_d ${_subdirs})
    tedge_linux_unfortify(${_d})
  endforeach()
endfunction()
if(mbedtls_POPULATED AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  include(CheckSymbolExists)
  check_symbol_exists(__GLIBC__ "features.h" TEDGE_LINUX_GLIBC)
  if(NOT TEDGE_LINUX_GLIBC)
    tedge_linux_unfortify(${mbedtls_SOURCE_DIR})
  endif()
endif()

option(TEDGE_WERROR "Treat warnings in the client's own code as errors" OFF)
set(_warnings -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
  $<$<BOOL:${TEDGE_WERROR}>:-Werror>)

# The agent's code apart from main(), shared with the tests.
add_library(tiny-edge-agent STATIC
  agent/config.c
  agent/identity.c
  agent/line.c
  agent/local.c
  agent/logs.c
  agent/publish.c
  agent/vitals.c
)
set_target_properties(tiny-edge-agent PROPERTIES C_STANDARD 11
  C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(tiny-edge-agent PUBLIC
  ${CMAKE_CURRENT_LIST_DIR}/agent
  ${CMAKE_CURRENT_LIST_DIR}/src)
target_compile_definitions(tiny-edge-agent PUBLIC _GNU_SOURCE
  TINY_EDGE_VERSION="${TEDGE_VERSION}")
target_compile_options(tiny-edge-agent PRIVATE ${_warnings})
target_link_libraries(tiny-edge-agent PUBLIC tedge::tedge m)

# What the agent offers follows the client's build.
set(_agent_features "")
if(TEDGE_FIRMWARE_UPDATE)
  list(APPEND _agent_features AGENT_FIRMWARE)
endif()
if(TEDGE_LOG_UPLOAD)
  list(APPEND _agent_features AGENT_LOG_UPLOAD)
endif()
math(EXPR _log_limit "${TEDGE_LOG_UPLOAD_MAX_BYTES} - 128")

add_executable(tiny-edge agent/main.c)
set_target_properties(tiny-edge PROPERTIES C_STANDARD 11
  C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_definitions(tiny-edge PRIVATE ${_agent_features}
  AGENT_LOG_LIMIT=${_log_limit}
  AGENT_DEVICE_TYPE="${TEDGE_DEVICE_TYPE}")
target_compile_options(tiny-edge PRIVATE ${_warnings})
target_link_libraries(tiny-edge PRIVATE tiny-edge-agent)
target_link_options(tiny-edge PRIVATE ${TEDGE_LINUX_BINARY_LINK_OPTIONS})

# --- Install ------------------------------------------------------------------
#
# Configure with -DCMAKE_INSTALL_PREFIX=/usr for a system install: the
# binary goes to /usr/bin and the configuration to /etc. DESTDIR stages
# the install for a package or an image.
include(GNUInstallDirs)
option(TEDGE_LINUX_INSTALL_SYSTEMD "Install the systemd unit" ON)
option(TEDGE_LINUX_INSTALL_SYSV "Install the SysV and BusyBox init script" OFF)
set(TEDGE_LINUX_SYSTEMD_UNIT_DIR lib/systemd/system CACHE STRING
  "Where the systemd unit goes (relative to the prefix, or absolute)")

install(TARGETS tiny-edge RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The unit and the init script name /usr/bin/tiny-edge; point them at the
# binary's real place.
set(_bin ${CMAKE_INSTALL_FULL_BINDIR}/tiny-edge)
foreach(_file tiny-edge.service tiny-edge.init)
  file(READ ${CMAKE_CURRENT_LIST_DIR}/packaging/${_file} _text)
  string(REPLACE "/usr/bin/tiny-edge" "${_bin}" _text "${_text}")
  file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/packaging/${_file}
    CONTENT "${_text}" @ONLY)
endforeach()
if(TEDGE_LINUX_INSTALL_SYSTEMD)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/packaging/tiny-edge.service
    DESTINATION ${TEDGE_LINUX_SYSTEMD_UNIT_DIR})
endif()
if(TEDGE_LINUX_INSTALL_SYSV)
  install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/packaging/tiny-edge.init
    DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/init.d RENAME tiny-edge)
endif()

# The firmware handlers, as <prefix>/lib/tiny-edge/firmware-<installer>.
if(TEDGE_FIRMWARE_UPDATE)
  foreach(_handler app-dir http mender openwrt rauc)
    install(PROGRAMS examples/firmware/handler/${_handler}
      DESTINATION lib/tiny-edge RENAME firmware-${_handler})
  endforeach()
endif()

# The example configuration, 0600, only when there is none: an install
# never replaces a device's settings.
set(_conf_dir ${CMAKE_INSTALL_FULL_SYSCONFDIR}/tiny-edge)
# file(INSTALL) adds DESTDIR itself; the check for an existing file must.
install(CODE "
  if(EXISTS \"\$ENV{DESTDIR}${_conf_dir}/tiny-edge.conf\")
    message(STATUS \"Kept: \$ENV{DESTDIR}${_conf_dir}/tiny-edge.conf\")
  else()
    file(INSTALL \"${CMAKE_CURRENT_LIST_DIR}/packaging/tiny-edge.conf\"
      DESTINATION \"${_conf_dir}\"
      PERMISSIONS OWNER_READ OWNER_WRITE)
  endif()
")

if(TEDGE_LINUX_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
