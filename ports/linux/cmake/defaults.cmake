# SPDX-License-Identifier: Apache-2.0
#
# The Linux port's defaults for the client's options, set before
# ports/posix declares them (cmake/options.cmake there). They are cache
# defaults: -D on the command line still wins.

# The naming of the other ports (thin-edge.io-nuttx, thin-edge.io-posix).
set(TEDGE_DEVICE_TYPE "tiny-edge-linux" CACHE STRING "Default device type")

# The firmware backend through install and commit commands
# (src/tedge_port_fw.c).
set(TEDGE_FIRMWARE_UPDATE ON CACHE BOOL "Firmware update")

# On: the allow-list comes from the configuration file (shell.allow), and
# an empty one refuses every command.
set(TEDGE_SHELL_COMMAND ON CACHE BOOL "Shell command operation (c8y_Command)")
set(TEDGE_SHELL_COMMAND_OUTPUT_BYTES 1024 CACHE STRING "Output kept from a command (bytes)")

# A Linux device has the RAM for these.
set(TEDGE_HEAP_SIZE 65536 CACHE STRING "Bytes the client may allocate (its own heap)")
set(TEDGE_TELEMETRY_BUFFER_BYTES 16384 CACHE STRING
  "Bytes held for telemetry that cannot be sent yet")
set(TEDGE_LOG_UPLOAD_MAX_BYTES 262144 CACHE STRING "Most bytes one request may send")
# Several operators, or a web terminal beside an SSH client. A session costs
# about 6 KB, and its TLS buffers only while it is open.
set(TEDGE_REMOTE_ACCESS_MAX_SESSIONS 10 CACHE STRING "Maximum concurrent sessions")
# The client's own log and up to seven from the configuration.
set(TEDGE_LOG_TYPE_SLOTS 8 CACHE STRING "Log types the client can hold")
