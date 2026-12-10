## Why

thin-edge.io is too large for many small Linux devices: routers, gateways
with 32 to 128 MB of flash, and single-board computers with a read-only
root file system and little room on the data partition. Its packages, the
MQTT broker it needs, and its plugins take more disk than these devices
have to spare, so they stay unmanaged.

tiny-edge already runs on POSIX: the POSIX port is the same client as on a
microcontroller, built as a C library with pthreads, BSD sockets, and
mbedTLS. A `tedge-minimal` built from it is 697,800 B stripped (macOS
arm64, `MinSizeRel`, every default feature and the shell command, mbedTLS
linked in). What is missing for a Linux device is everything around the
library: a daemon with a configuration file, service files, the device's
own vitals and logs, a way for local programs to send data, firmware update
through the installers Linux devices use (RAUC, SWUpdate, a script), and
small static binaries for the CPUs these devices have.

This change adds a Linux port that offers that as one small, standalone
binary, `tiny-edge`. It has less functionality than thin-edge.io, and says
so, but it fits where thin-edge.io does not.

## What Changes

- **A Linux port, `ports/linux/`**, built on the POSIX port's sources, as
  the NuttX port is (`linux` builds on `posix` in
  `scripts/check-portability.py`). The `tedge` library stays in
  `ports/posix/`; `ports/linux/` adds the Linux-only pieces and the agent.
- **The `tiny-edge` daemon**: a configuration file (`key = value`,
  default `/etc/tiny-edge/tiny-edge.conf`), command-line flags that
  override it, a clean stop on `SIGTERM` and `SIGINT`, and logs on
  standard error or syslog.
- **Device vitals**: uptime, load, memory, the agent's own memory, the
  temperature where there is a thermal zone, and the free space of the
  state directory's file system, from `/proc`, `/sys`, and `statvfs()`, on
  an interval, with the unit in each series name.
- **Log upload of files** named in the configuration (`log.<type> =
  /path`), or of a command's output (`log.<type> = !journalctl ...`): the
  end of the file, within the upload limit.
- **Restart (`c8y_Restart`)** through a configured command (the packaged
  configuration uses `/sbin/reboot`), or by starting the agent again when
  none is set.
- **Firmware update through commands**: the image is written to a file,
  a configured install command installs it (`rauc install`,
  `swupdate -i`, or a script), a commit command confirms it, and an
  optional rollback command restores the old one. A reboot command boots
  the new image, and the boot ID tells a reboot from a restart of the
  agent. The core's trial, confirm, and rollback flow is kept unchanged.
- **Local telemetry without a broker**: a Unix datagram socket
  (`/run/tiny-edge/tiny-edge.sock`, mode 0660) takes one text line per
  measurement, event, or alarm, and `tiny-edge publish ...` sends to it.
- **Shell command and remote access** as on POSIX, with the allow-lists
  read from the configuration file. An empty shell allow-list still refuses
  every command.
- **Small builds**: CMake with size-first defaults, an option for static
  linking, and a script that cross-compiles static musl binaries with
  `zig cc` for x86_64, aarch64, armv7 (hard-float), armv6, and mipsel if
  it works.
- **Packaging**: a systemd unit, a SysV and BusyBox init script, an
  example configuration, and `cmake --install` rules.
- **Generic options in the POSIX port**, each keeping today's behavior when
  unset: a firmware backend and extra sources supplied by a port that
  builds on it, a shell allow-list and a command runner given at run time,
  a log line callback, and a log level at start. `getentropy()` falls back
  to `/dev/urandom` on old kernels.
- **CI**: `.github/workflows/linux.yml` builds natively and runs the tests,
  cross-builds the static binaries, reports their sizes against a budget,
  runs each under QEMU, and keeps them as artifacts. The release attaches
  them.
- **Documentation**: `ports/linux/README.md`, and Linux in the top-level
  README's port table and layout.

## Non-goals

- No Linux code in `core/` or `provisioning/`, and no change to the port
  interface (`include/tedge/port/`). A need for one is proposed
  separately; see "Follow-ups" in the design. Two portable core bug fixes
  that the port found (a constant initializer Clang 14 refused, and an
  unaligned access in the telemetry ring) are the only core changes; see
  "Core fixes" in the design.
- Not a replacement for thin-edge.io. No software management, no local MQTT
  broker or thin-edge.io MQTT API, no child devices or services, no
  plugins or workflows, no configuration management of arbitrary files, no
  `tedge` CLI, and no cloud other than Cumulocity.
- No distribution packages (`.deb`, `.rpm`, `.apk`, `.ipk`) and no Yocto or
  Buildroot recipes. The release offers static binaries and the service
  files; recipes can follow.
- No image signing or verification in tiny-edge. The installer does that
  (RAUC bundles and SWUpdate images are signed).
- No macOS or other POSIX systems: the port uses `/proc`, the boot ID,
  `close_range()`, and Linux's abstract socket addresses. The POSIX port stays the choice
  for macOS.
- No gateway transport until it is done on the other ports
  (`openspec/changes/gateway-transport`).

## Build options

New in `ports/linux/` (CMake):

| Option | Default | Cost |
|---|---|---|
| `TEDGE_LINUX_STATIC` | `OFF` (`ON` in the cross-build script) | A static binary carries its C library. Measured, static musl and stripped: 729,392 B on x86_64, 727,152 B on aarch64, 667,668 B on armv7, 664,672 B on armv6; the dynamic glibc build on aarch64 is 659,768 B |
| `TEDGE_LINUX_LTO` | `OFF` | Where the compiler has it. Saves 7,376 B (1%) on aarch64, so it stays off by default and in the release build |
| `TEDGE_LINUX_STRIP` | `ON` | Removes symbols from the installed binary |
| `TEDGE_LINUX_TESTS` | `ON` when built on its own | Test programs only, not installed |
| `TEDGE_LINUX_INSTALL_SYSTEMD`, `TEDGE_LINUX_INSTALL_SYSV` | `ON`, `OFF` | Installed files only |

New in `ports/posix/`, generic, off or unset by default:

| Option or field | |
|---|---|
| `TEDGE_POSIX_FIRMWARE_BACKEND` (CMake option) | A port building on POSIX implements `firmware.h`. `TEDGE_FIRMWARE_UPDATE` is allowed only when it is on |
| `TEDGE_POSIX_EXTRA_SOURCES`, `TEDGE_POSIX_EXTRA_INCLUDE_DIRS` (CMake variables) | Sources compiled into `tedge`, and public include directories, from a port building on POSIX |
| `tedge_posix_config.shell_allow_list` | The shell allow-list at run time. NULL keeps `TEDGE_SHELL_COMMAND_ALLOW_LIST` |
| `tedge_posix_config.run_command` | A function that runs a shell command. NULL keeps `popen()` |
| `tedge_posix_config.log_line` | A function that receives each log line instead of standard error. NULL keeps standard error |
| `tedge_posix_config.log_level` | The log level at start. 0 keeps `TEDGE_LOG_LEVEL` |
| `tedge_posix_log()` | Writes a line the way the client's own lines are written |

The Linux build's defaults for existing options differ from the POSIX
port's: firmware update and the shell command on, a larger heap, telemetry
buffer, and log upload limit, and the device type `thin-edge.io-linux`
(design, "Build defaults").

The cost on disk of each target is measured (tasks 2.2 and 2.4) and
recorded in `ports/linux/README.md`, with what each feature saves on
aarch64 (2.5 KB to 12.5 KB each; 71 KB with seven features off).
`ports/linux/size-budget.txt` sets each target's limit to the measured size
plus 10%. Memory use (resident set size) is measured and reported, not
gated: about 740 KB on aarch64 before the agent connects.

## Capabilities

### New Capabilities

- `tedge-linux-port`: tiny-edge as a standalone Linux daemon: its build and
  size, its configuration file and flags, the device vitals, log upload of
  files, restart, firmware update through install, commit, and rollback
  commands, the local telemetry socket and `tiny-edge publish`, the
  security defaults, packaging, and the limits on what the port may change
  outside `ports/linux/`.

### Modified Capabilities

None. The port implements the existing requirements of the client
(`device-management-features`, `tedge-firmware-update`, and the others) on
one more platform. The POSIX port's new options keep today's behavior when
they are not set.

## Impact

- **Where:** `ports/linux/` (new), small additions to `ports/posix/`,
  `scripts/check-portability.py`, two CI workflows, and the top-level
  README. In `core/`, only the two bug fixes in `tedge_self_params.c` and
  `tedge_telemetry.c`; nothing in `provisioning/`.
- **Public `tedge_*` API:** unchanged.
- **Port interface (`include/tedge/port/`):** unchanged. `firmware.h` gets
  its first POSIX implementation, in `ports/linux/`.
- **POSIX port API (`tedge/posix.h`):** four optional fields,
  `shell_allow_list`, `run_command`, `log_line`, and `log_level`, and the
  function `tedge_posix_log()`.
- **Linux port API (`tedge/linux.h`, new):** the firmware commands and the
  start-up check of a trial image, for applications other than the agent
  that want the same backend.
- **Messages the device sends:** the same messages as the other ports.
  `tedge_OS` reports `linux` and the kernel release; `c8y_Hardware`
  reports the device-tree or DMI model when there is one, else the machine
  type. The agent adds the `device` and `disk` measurements.
- **Dependencies:** mbedTLS 4.1 from the existing fetch logic; zig for the cross
  builds, pinned in the build script and CI; Docker for local testing on Linux.
- **Other repository:** none. thin-edge/microcontroller-devices is not
  changed.
