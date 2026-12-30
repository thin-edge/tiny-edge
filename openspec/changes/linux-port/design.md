## Context

tiny-edge has four ports. The POSIX port (`ports/posix/`) is a CMake
library for Linux and macOS: pthreads, a file per settings key, BSD
sockets with mbedTLS (`ports/common/`), and a restart that runs the
program again with `execv()`. It has no `firmware.h`, and its shell
command and allow-list are fixed at build time. The NuttX port
(`ports/nuttx/`) showed how a port can build on the POSIX port's sources:
it compiles them unchanged, adds its own pieces, and asked the POSIX port
only for generic options (thread stacks, the MAC through an `ioctl`, a
restart callback, no `exec()`).

A Linux device that thin-edge.io does not fit needs the same thing NuttX
needed: the POSIX port's client, plus what the platform has of its own.
For Linux that is a daemon, its configuration and service files, the
system's vitals and log files, an installer for firmware, a local way in
for data, and binaries for small CPUs.

Where things stand, and where this change takes Linux:

| | POSIX port today | Linux after this change | thin-edge.io |
|---|---|---|---|
| Form | A library and a sample | One daemon binary, `tiny-edge` | Several binaries, a broker, plugins |
| Configuration | The application's code | `/etc/tiny-edge/tiny-edge.conf` and flags | `tedge config`, TOML |
| Telemetry from local programs | The application's code | A Unix datagram socket, `tiny-edge publish` | MQTT on the local broker |
| Vitals | None | `device` and `disk` measurements | collectd, optional |
| Log upload | The client's own log | The client's log and configured files | Files and plugins |
| Restart | `execv()` | A configured command, or `execv()` | `init 6` or a configured command |
| Firmware update | Not available | Install, commit, and rollback commands | Workflows, `c8y_Firmware` plugin |
| Shell command, remote access | Build-time allow-lists | Allow-lists in the configuration file | Yes |
| Software, configuration files, child devices | No | No | Yes |

## Goals / Non-Goals

**Goals:**

- One binary, with no runtime dependency other than the kernel and
  `/bin/sh`, that a device with a few MB to spare can run.
- Reuse of the POSIX port's sources and `ports/common/`, not copies, and
  no Linux code in `core/`. The only core changes are two portable bug
  fixes this port found (see "Core fixes").
- Firmware update with the core's trial, confirm, and rollback flow,
  through the installers Linux devices already use.
- A way for scripts and local programs to send data without a broker.
- Static binaries for the CPUs small Linux devices have, with their sizes
  measured in CI.

**Non-Goals:**

- Feature parity with thin-edge.io (see "Out of scope" below).
- Changes to the interfaces of `core/`, `provisioning/`, or the port
  interface.
- Distribution packages and build-system recipes.
- macOS or other POSIX systems.

## Decisions

### Layout of `ports/linux/`

```
ports/linux/
├── CMakeLists.txt        the Linux defaults, then ports/posix as a
│                         subdirectory with the firmware sources, the
│                         tiny-edge binary, tests, and install rules
├── README.md
├── cmake/
│   ├── defaults.cmake    Linux defaults for the client's options
│   ├── size.cmake        build type, sections, LTO, strip, static
│   └── zig.cmake         toolchain file for zig cc cross builds
├── include/tedge/
│   └── linux.h           the firmware commands, for any application
├── src/
│   ├── tedge_port_fw.c   firmware.h through commands
│   ├── tedge_fw_state.c  the firmware state file and its decisions (pure)
│   └── tedge_linux_cmd.c running a configured command: /bin/sh -c,
│                         a timeout, a process group, output to the log
├── agent/
│   ├── main.c            flags, configuration, signals, the main loop
│   ├── config.c          the configuration file parser
│   ├── vitals.c          /proc and statvfs()
│   ├── logs.c            the log types: the end of a file
│   ├── local.c           the local socket
│   ├── line.c            the local line format parser (pure)
│   ├── publish.c         tiny-edge publish
│   └── identity.c        os-release, device-tree and DMI model, the
│                         device ID
├── packaging/
│   ├── tiny-edge.service
│   ├── tiny-edge.init    SysV and BusyBox
│   └── tiny-edge.conf    the example configuration
├── scripts/
│   ├── build-static.sh   zig cc cross builds, one or more targets
│   └── size-check.sh     sizes against size-budget.txt
├── size-budget.txt
└── tests/                ctest: config, line, fw state, fw commands,
                          fw end to end, log tail, vitals, identity,
                          smoke
```

The `tedge` library is still built by `ports/posix/CMakeLists.txt`.
`ports/linux/CMakeLists.txt` sets its defaults, turns on
`TEDGE_POSIX_FIRMWARE_BACKEND`, sets `TEDGE_POSIX_EXTRA_SOURCES` to its
three sources and `TEDGE_POSIX_EXTRA_INCLUDE_DIRS` to its `include/`, adds
`ports/posix` with `add_subdirectory()`, and builds the agent against
`tedge::tedge`. `scripts/check-portability.py` gets
`BUILDS_ON = {"nuttx": {"posix"}, "linux": {"posix"}}`.

The configuration of the build is checked at configure time:
`CMAKE_SYSTEM_NAME` must be `Linux`, which a cross build sets too, or
`Darwin` for a development build on a Mac. On macOS, `/proc`, `/sys`, and
abstract socket addresses have stand-ins (`getifaddrs()` for the MAC,
`getloadavg()` and `kern.boottime` for vitals, a path socket for
`tiny-edge publish`'s answer); it is not a product target.

*Alternative:* the agent in `ports/linux/samples/agent/`, as on NuttX. The
agent is the product here, not a sample, so it gets its own directory and
install rules. An application that only wants the library and the firmware
backend uses `tedge::tedge` and `<tedge/linux.h>` without the agent.

### The POSIX port gains generic options

| Option or field | Why Linux needs it | Behavior when unset |
|---|---|---|
| `TEDGE_POSIX_FIRMWARE_BACKEND` (CMake option) | `options.cmake` stops the build when `TEDGE_FIRMWARE_UPDATE` is on. A port that implements `firmware.h` turns this on; the firmware options (`TEDGE_FIRMWARE_STACK_SIZE`, `_CONFIRM_AFTER_CONNECT`, `_CONFIRM_TIMEOUT_S`, `_PROGRESS`, `_PROGRESS_PERCENT`) are then declared with the NuttX port's defaults | `TEDGE_FIRMWARE_UPDATE=ON` stops the build, as today |
| `TEDGE_POSIX_EXTRA_SOURCES`, `TEDGE_POSIX_EXTRA_INCLUDE_DIRS` (CMake variables) | The port's sources are compiled into `tedge`, with `ports/posix/src` as a private include directory, and its headers are public | Nothing is added |
| `shell_allow_list` | The allow-list comes from the configuration file, not the build | `TEDGE_SHELL_COMMAND_ALLOW_LIST` |
| `run_command` | A shell command runs in its own process group with a clean signal mask, and a timeout stops the whole group | `popen()`, as today |
| `log_line` | Syslog on devices without journald | Standard error, as today |
| `log_level` | `agent.log_level` at start, never above `TEDGE_LOG_LEVEL` | `TEDGE_LOG_LEVEL` |
| `tedge_posix_log()` | The agent's own lines go the same way as the client's: `log_line` or standard error, and the log ring | (a function, always there) |

`tedge_shell_cmd.c` passes the run-time list to the core's
`tedge_shell_command_allowed()` and `tedge_shell_help_text()`, which
already take the list as an argument. With an empty run-time list the
reason says "its allow-list is empty" without naming the build option.
`tedge_port_log.c` hands the line to `log_line` without its time stamp,
level, and newline (syslog adds its own) instead of `fputs()`; the log ring
is fed as before.

`getentropy()` falls back to reading `/dev/urandom` when it fails with
`ENOSYS`, for kernels older than 3.17. The POSIX port already sets its
sockets close-on-exec.

The POSIX tests cover the run-time list (set, empty, and unset), the
runner, `log_line`, and `log_level`.

### What the agent does

`tiny-edge` with no subcommand runs the daemon:

1. Parse the flags, read the configuration file, and merge them (flags
   win). A configuration error ends the process with status 78
   (`EX_CONFIG`), which the systemd unit does not restart.
2. Catch `SIGTERM`, `SIGINT`, and `SIGHUP` with `sigaction()` and a
   self-pipe. No signal is blocked, so the client's threads and every
   command the agent runs start with an empty signal mask.
3. Work out the identity: the firmware name and version (see "Firmware
   version"), and the hardware model from `/proc/device-tree/model` or
   `/sys/class/dmi/id/product_name`.
4. Run the firmware start-up check (`tedge_linux_fw_start()`). It never
   resets the device itself: it returns "run" or "reboot", and on "reboot"
   the agent runs the firmware reboot command before the client starts.
5. Work out the device ID (see "The device ID"), then
   `tedge_posix_configure()`, `tedge_init()`, the tenant, the one-time
   password, and the log types, then `tedge_start()`.
6. Open the local socket.
7. Loop on `poll()` over the self-pipe and the socket, with the time to
   the next vitals as the timeout. The first vitals are sent 30 s after the
   start. `SIGTERM` or `SIGINT` calls `tedge_stop()` (at most 10 s),
   removes the socket file, and exits with status 0. `SIGHUP` is logged
   and ignored: the configuration is read at start only.

The client's own threads do the connection and the operations. The main
loop only reads the socket and sends the vitals, so it stays small.

There is no daemon mode. The agent runs in the foreground under systemd,
BusyBox's `start-stop-daemon -b`, procd, runit, and s6, and none of them
needs it to fork. This drops the "foreground" flag the brief listed:
forking and a PID file add code that no supported init system needs.

Subcommands and flags:

| Command | |
|---|---|
| `tiny-edge [flags]` | Run the daemon |
| `tiny-edge publish <line>` | Send one line to the local socket and wait for the answer. `tiny-edge publish -` sends each line of standard input |
| `tiny-edge --check [flags]` | Read the configuration, print what the daemon would use (secrets hidden), warn about likely mistakes, and exit |
| `tiny-edge --version` | Print the agent's and the client's version |

| Flag | Configuration key |
|---|---|
| `-c`, `--config <path>` | The configuration file (default `/etc/tiny-edge/tiny-edge.conf`) |
| `-s`, `--state-dir <path>` | `agent.state_dir` |
| `-t`, `--tenant <host>` | `c8y.url` |
| `-o`, `--one-time-password <otp>` | `c8y.one_time_password`. The argument is wiped from the process's command line after it is read, so `ps` does not show it. The `TINY_EDGE_OTP` environment variable is read the same way, and removed from the environment |
| `-d`, `--device-id <id>` | `device.id` |
| `-i`, `--interface <name>` | `device.interface` |
| `-l`, `--log-level <level>` | `agent.log_level` |
| `--syslog` | `agent.log = syslog` |

A restart starts the agent again with its own command line, less the
one-time password in every form `getopt_long()` accepts (`-o x`, `-ox`,
`--one-time-password x`, `--one-time-password=x`, and any unambiguous
prefix such as `--one=x`), so a one-time password is never applied twice
by a restart.

`tiny-edge publish` reads neither the configuration file nor the state
directory: the socket is `-s`, else `$TINY_EDGE_SOCKET`, else the default.
A user who may send telemetry needs no right to read the configuration.

`--check` reads the configuration and the flags, works out the identity
(it reads a kept device ID but never writes one), prints every setting
with secrets hidden, and warns about likely mistakes: a configuration file
with a secret that others can read, a log path that is missing or not a
regular file, a restart command that is not executable, a firmware version
that is a fixed string while an install command is set, and firmware
update advertised without an install command.

### The device ID

`device.id` when set. Otherwise the ID made at the first start, kept in
`<state_dir>/device-id`, so it does not change when an interface is added,
renamed, or comes up in another order. The first time, it is
`tedge-<MAC>` of `device.interface`, else of the best interface in
`/sys/class/net`: loopback, bridges, and virtual interfaces (`docker`,
`veth`, `br`, `virbr`, `tun`, `tap`, `wg`, and others) are skipped; a
physical interface (with `device/`) comes before a virtual one, a wired one
(`eth`, `en`) before a wireless one (`wl`), and then the name decides. The
interface need not be up. With no interface yet (early boot), the agent
retries for 60 s and then exits with status 75 (`EX_TEMPFAIL`), so the
service manager starts it again.


### The configuration file

One setting per line, `key = value`. Blank lines and lines whose first
non-space character is `#` are ignored; a `#` later in a line is
part of the value, so commands may contain one. Space around the key and
the value is trimmed; there is no quoting. A key given twice keeps the last
value. An unknown key is a warning, so a newer configuration still works
with an older agent. A line without `=`, a value that does not parse, or a
line over 512 bytes is an error, reported with its line number.

A missing file is an error when `-c` names it, and a notice for the
default path, so the binary can run from flags alone.

Values the agent cannot use stop it with status 78: a relative path, a
socket path of 108 bytes or more, a one-time password over 64 bytes, a
number out of its range, and an install command with no way to reboot
(`firmware.install_command` set while `firmware.reboot_command` resolves to
nothing other than `none`).

| Key | Default | Flag | |
|---|---|---|---|
| `agent.state_dir` | `/var/lib/tiny-edge` | `-s` | The client's settings, device key, certificate, and firmware state. Mode 0700. Must survive a firmware update (see "Firmware update") |
| `agent.log_level` | `info` | `-l` | `error`, `warning`, `info`, or `debug`. Lower than the build's `TEDGE_LOG_LEVEL` only |
| `agent.log` | `stderr` | `--syslog` | `stderr` or `syslog` (facility `daemon`, identity `tiny-edge`) |
| `c8y.url` | The build's `TEDGE_C8Y_URL` | `-t` | The tenant's host |
| `c8y.one_time_password` | (none) | `-o` | Applied once: see "Security" |
| `c8y.bootstrap_user`, `c8y.bootstrap_password` | (none) | | Builds with `TEDGE_AUTH=bootstrap` only |
| `device.id` | Kept in `<state_dir>/device-id`, made from a MAC the first time | `-d` | The external ID: see "The device ID" |
| `device.name` | The external ID | | |
| `device.type` | `tiny-edge-linux` | | |
| `device.interface` | The best interface (see "The device ID") | `-i` | Its MAC makes the ID the first time |
| `vitals.interval` | `300` | | Seconds between vitals, 10 to 86400; `0` turns them off |
| `vitals.disk` | `agent.state_dir` | | The path whose file system the `disk` measurement describes |
| `log.<type>` | (none) | | A file offered as log type `<type>`, for example `log.syslog = /var/log/messages`, or a command's output with a leading `!`, for example `log.journal = !journalctl -n 2000 --no-pager`. `<type>` is 1 to 31 letters, digits, `_`, or `-`, and not `tedge-log`. At most `TEDGE_LOG_TYPE_SLOTS - 1` |
| `restart.command` | (none: the agent restarts itself) | | Run for `c8y_Restart`, for example `/sbin/reboot` |
| `restart.timeout` | `120` | | Seconds to wait for the system to stop the agent after the restart command succeeded, 1 to 3600 |
| `firmware.name` | `ID` from `/etc/os-release`, else `tiny-edge` | | The firmware name Cumulocity shows and compares |
| `firmware.version` | `VERSION_ID` from `/etc/os-release`, else the agent's version | | |
| `firmware.version_command` | (none) | | Its first line of output is the version; wins over `firmware.version` |
| `firmware.install_command` | (none: firmware updates fail) | | Installs the image; the image's path is `$1` |
| `firmware.install_timeout` | `1800` | | Seconds before the install command is stopped and the update fails, 10 to 86400 |
| `firmware.commit_command` | (none) | | Confirms the running image, for example `rauc status mark-good`. Stopped after 20 s |
| `firmware.rollback_command` | (none: the bootloader rolls back) | | Restores the previous image when the new one did not confirm. Stopped after 300 s |
| `firmware.reboot_command` | `restart.command` | | Run to boot the new image after the install, and after a rollback. `none`: the agent only starts itself again (an installer that takes effect without a reboot) |
| `firmware.trial_boots` | `1`, or `3` with `firmware.reboot_command = none` | | Boots (or, with `none`, starts) of an unconfirmed image before the rollback command runs, 1 to 100 |
| `firmware.image_dir` | `<agent.state_dir>/firmware` | | Where the image is written; needs room for one image |
| `shell.allow` | (none: every command is refused) | | Command prefixes the cloud may run, comma-separated |
| `remote_access.allow` | (none: the build's policy) | | `host:port` targets, comma-separated, or `none`. Narrows the build's policy, never widens it |
| `local.socket` | `/run/tiny-edge/tiny-edge.sock` | | The local socket; empty turns it off |
| `local.group` | `tiny-edge` | | The group that may send to it |

Durations are whole seconds.

Every configured command is run the same way (`src/tedge_linux_cmd.c`):
`fork()` and `execve("/bin/sh", "-c", command, "tiny-edge", arg)`, so the
argument is `$1` and is never parsed by the shell. The child gets default
signal actions and an empty signal mask, its own process group, standard
input from `/dev/null`, and no descriptor above 2 (`close_range()`, or a
loop where it is missing). Its output goes into the agent's log, one line
at a time. At the timeout the group gets `SIGTERM`, and `SIGKILL` 2 s
later.

### Device vitals

Every `vitals.interval` seconds, two measurements. The unit is in the
series name, because the client sends no units on its local topics:

| Type | Series | Source |
|---|---|---|
| `device` | `uptime_h` | `/proc/uptime`, in hours |
| `device` | `load_1m` | `/proc/loadavg` |
| `device` | `memory_available_kib` | `MemAvailable` in `/proc/meminfo` (`MemFree + Buffers + Cached` before Linux 3.14) |
| `device` | `memory_used_pct` | `MemTotal` and the above |
| `device` | `agent_rss_kib` | `/proc/self/statm` |
| `device` | `temperature_c` | `/sys/class/thermal/thermal_zone0/temp`, left out when missing |
| `disk` | `free_mib` | `statvfs(vitals.disk)`, blocks free to the agent |
| `disk` | `used_pct` | `statvfs(vitals.disk)` |

Two types, not one, because the core builds a measurement in a 224-byte
buffer: all eight series with a timestamp do not fit. The core also formats
a value through a `long` with two decimals, which on a 32-bit device
overflows above 21,474,836; KiB, MiB, and hours keep real values far below
that, and each value is capped at 21,000,000. A test checks that both
measurements fit with the largest values.

These sit beside the client's own health measurement
(`TEDGE_HEALTH`), which reports the client and not the device.

### Log upload of files

Each `log.<type>` registers a reader with `tedge_register_log_type()`. The
core caps a log at `TEDGE_LOG_UPLOAD_MAX_BYTES` and keeps the first
bytes, so the reader chooses where to start: it reads the file backwards in
blocks to find the earliest line from which the matching lines fit in the
limit, and then writes forwards from there. The newest lines are what an
operator wants.

- `searchText` keeps the lines that contain it; `maximumLines` keeps the
  last that many.
- `dateFrom` and `dateTo` are ignored: log lines have no common time
  format. The README says so.
- The core runs the reader twice (to measure, then to send). The reader
  keeps the start and end offsets, the file's device and inode, and the
  filters from the first pass, and reuses them for the second call (within
  60 s, with the same filters), so a growing file sends the same bytes
  twice. The snapshot is cleared after the second pass, so the next request
  reads the file again. A rotated file (a new inode) starts over. If the
  second pass is still shorter (a file truncated in place), the core pads
  the upload to the measured length.
- Files are opened with `O_NOFOLLOW` and must be regular files
  (`fstat()`), so a symbolic link, a device, or a FIFO is refused.
  `--check` warns about each.
- A line longer than the limit is sent as its last bytes; `searchText` is
  looked for in the first 8 KiB of a line.
- `log.<type> = !<command>`: the first pass runs the command (30 s limit)
  into
  `<state_dir>/log-<type>.out` (0600), keeping only its last
  `TEDGE_LOG_UPLOAD_MAX_BYTES` or so, and both passes read that file as
  above. The file is deleted after the second pass.
- The client's own log stays available as `tedge-log`.

### The local socket

A Unix datagram socket, bound at `local.socket` (default
`/run/tiny-edge/tiny-edge.sock`), opened with `SOCK_CLOEXEC`. The agent
creates the directory if it is missing (one level: `/run` must exist), and
sets its mode (0750, or 0700 without the group) and group only when it
created it or when it is named `tiny-edge`, so it never changes `/run` or
`/tmp`. The socket's group is `local.group` and its mode 0660. If the group
does not exist, the socket is 0600 and only the agent's user can send. A
socket file left by a crash is removed before the bind; any other kind of
file at the path is an error.

A datagram holds one or more lines, separated by `\n`, at most 2048 bytes.
Each line is one of:

```
measurement [@<time>] <type> <series>=<number> [<series>=<number> ...]
event [@<time>] <type> <text>
alarm <severity> <type> <text>
clear <type>
```

| Part | Rule |
|---|---|
| `<type>`, `<series>` | 1 to 39 characters: letters, digits, `_`, `-` |
| `<number>` | A decimal number (`strtod()`), finite; no hex, `inf`, or `nan`. Sent with two decimals, as the core sends every value. Its size must be below what the core can format: `LONG_MAX / 100`, so 21,474,835 on a 32-bit device |
| Values per measurement | 1 to 8, and the message must fit the core's buffer |
| `<severity>` | `critical`, `major`, `minor`, or `warning` |
| `<text>` | The rest of the line: 1 to 128 bytes of valid UTF-8, no control characters. Once escaped for JSON it must fit the core's buffers: 137 bytes for an alarm, 157 for an event |
| `@<time>` | Unix time in seconds, optional; the time of the event or measurement. Alarms have no time in the client's API |
| Space | One or more spaces or tabs between parts |
| Blank lines and `#` lines | Ignored |

Examples:

```
measurement env temperature=21.5 humidity=40
event door_open Door opened by the service technician
alarm major disk_full The data partition is 95% full
clear disk_full
```

Every line of a datagram is checked before any is sent, so a datagram is
taken whole or not at all. The agent answers each datagram that came from
an abstract address (as `tiny-edge publish` binds) with one datagram, sent
without blocking: `ok`, or `error <line>: <reason>`. A sender that did not
bind, or bound to a file, gets no answer, so `socat` and `logger`-style
senders work too, and the agent never sends to a path a sender chose. A
datagram longer than 2048 bytes is refused whole.
`tiny-edge publish` binds to an abstract address (Linux autobind), sends,
waits up to 2 seconds, prints the error if there is one, and exits with 0
(ok), 1 (refused), or 2 (no daemon). A line the client cannot queue
because its buffer is full is answered `error 1: the client's buffer is
full`; the client counts it as dropped, as for any telemetry.

The parser (`agent/line.c`) is pure and unit-tested; the socket code only
reads datagrams and calls the client.

*Alternative:* a stream socket or a FIFO. A datagram keeps each message
whole with no framing, needs no connection state, and lets a sender that
does not care skip the answer.

### Restart

`c8y_Restart` goes through the core as on every port: the
`restart_request` hook, the operation marked as running, then
`tedge_device_reset()`, which calls the port's reset and, through
`tedge_posix_config.restart`, the agent's restart function.

| `restart.command` | What a restart does |
|---|---|
| Not set | The agent starts again with `execv()` of its own command line (less `-o`). Under systemd the PID stays the same. The device does not reboot |
| Set | The agent's `restart_request` hook first checks that the command's program exists and is executable, and refuses the operation with that reason if not. At the reset, the agent flushes its log and runs the command (60 s limit). If it exits with 0, the agent waits up to `restart.timeout` seconds for the system to stop it. A `SIGTERM` during the wait ends the process with status 0 at once, without `tedge_stop()`, so nothing the core does on a stop can touch the restart marker. If the command fails or the time passes, the agent logs an error, closes its socket, and starts again with `execv()` |

After the reboot or the new start, the core finds the restart marker and
reports the operation as successful, as on the other ports. The case
"command succeeded but the system did not stop" is reported as success
too, since the agent did restart; the log says what happened.

The default is no command, so a binary run by hand or in a container never
reboots its host. The packaged configuration sets
`restart.command = /sbin/reboot`, so an installed device reboots, which is
what an operator means by a restart. The README says both.

The restart function never returns: it ends in `execv()` (with the
signal mask cleared) or `_exit()`. The POSIX port's fallback after a
restart function that returns is logged as an error.

### Firmware update

The core's flow (`core/src/tedge_firmware.c`) is unchanged: it refuses an
image that is already running (same name and version), downloads into the
port's slot, saves its marker (`name,version`) in the settings, calls
`tedge_port_fw_request_trial()`, and resets. After the reset it calls
`tedge_port_fw_is_confirmed()` and, on `tedge_fw_on_connected()`,
decides with `tedge_fw_boot_outcome()`: not confirmed is a trial to
confirm; confirmed with the new version is done; confirmed with another
version was rolled back. A trial image that does not confirm within
`TEDGE_FIRMWARE_CONFIRM_TIMEOUT_S` (900 s) resets the device. This is
MCUboot's model: a new image is booted once on trial, and kept only once it
confirms itself.

On Linux the slot is a file and the bootloader is whatever the install
command drives. The port keeps one state file, `<state_dir>/firmware/state`,
written atomically (a temporary file, `fsync()`, `rename()`), holding the
phase, the version that was running when the install began (`R`), the count
of boots (or starts) on trial, a count of attempts, and the boot ID
(`/proc/sys/kernel/random/boot_id`, `-` when missing) at the last start:

```
installing <R> 0 0 <boot>
trial <R> <count> <attempts> <boot>
rolledback <R> <count> <attempts> <boot>
```

A state file that does not parse is deleted, with an error in the log.

`V` below is the running version, worked out at start (see "Firmware
version"). "Reboots" means `firmware.reboot_command` is not `none`.

| Call or moment | What the port does |
|---|---|
| `tedge_port_fw_begin()` | Fails with `-ENOTSUP` when `firmware.install_command` is not set. Creates `firmware.image_dir` (0700), removes a leftover image, opens `image.part` (0600, `O_NOFOLLOW`), and logs the free space |
| `tedge_port_fw_write()` | Writes the bytes. A full disk returns `-ENOSPC` with a log line that names `firmware.image_dir`, and the partial image is deleted |
| `tedge_port_fw_finish()` | `fsync()`, close, rename `image.part` to `image` |
| `tedge_port_fw_request_trial()` | Writes `installing V`. Runs `firmware.install_command` with the image's path as `$1`, stopped after `firmware.install_timeout`, and deletes the image. Exit 0: writes `trial V 0 0 <boot>` and returns 0; the core then resets, and the reset runs `firmware.reboot_command`. Any other result: deletes the state file and returns `-EIO` (`-ETIMEDOUT` for the timeout); the core fails the operation, and the device keeps running the old image without a restart |
| Start-up, `tedge_linux_fw_start()` | See the next table. Returns "run" or "reboot"; the agent runs `firmware.reboot_command` for "reboot" |
| `tedge_port_fw_is_confirmed()` | False while the phase is `installing`, `trial`, or `rolledback` and `R != V`; true otherwise |
| `tedge_port_fw_confirm()` | Runs `firmware.commit_command`, if set, with a 20 s limit (below the core's wait for a confirm). Exit 0: deletes the state file and returns 0. Otherwise returns `-EIO`: the image stays on trial, and the core's deadline resets the device |
| `tedge_port_fw_running_version()` | `V` |

At start-up (`src/tedge_fw_state.c`, pure):

| State at start | Decision |
|---|---|
| No state file | Run |
| `trial`, count 0, reboots, the same boot ID as the install, and `R == V` | The reset after the install did not reboot the system (the reboot command failed, or the agent crashed in the wait). Ask for the reboot again, at most 3 times, then give up: the state is deleted with an error, and the core reports the update as rolled back |
| Any phase with `R == V` | The old image runs: the bootloader or the rollback command restored it, or the install never took effect. The state is deleted |
| `installing` or `trial` with `R != V` | The new image runs on trial. The count goes up by one if this is a new boot (or every start, without reboots or without a boot ID). Above `firmware.trial_boots`, with a rollback command: the phase becomes `rolledback`, the state is saved, and the rollback command runs; on success "reboot", on failure "run" |
| `rolledback` with `R != V` | The rollback did not take effect. Run the rollback command again, at most twice in all; after that the image stays on trial for the core's deadline, and no more rollbacks run |

`installing` and `trial` are treated alike, because power can fail after
an A/B installer has switched slots but before the port wrote `trial`.

What happens in each case:

| Case | Result in Cumulocity |
|---|---|
| Install command fails or times out | The operation fails with the reason; no restart; the old image runs |
| Power lost during the download | The core reports "the device restarted while the operation was running" |
| Power lost during the install, old slot still active | `R == V` at start: the state is cleared; the core reports the operation failed |
| New image boots and connects, commit succeeds | Confirmed: the operation succeeds and the twin shows the new version |
| New image boots, commit fails | Stays on trial; after 900 s the core resets; the bootloader or the rollback command restores the old image; the old image reports the operation failed, "rolled back" |
| New image cannot reach the cloud | The same: reset after 900 s, then rollback |
| New image crashes the agent and systemd restarts it | Without reboots, each start counts, and with `trial_boots = 3` the fourth start rolls back. With reboots, only a new boot counts, so a crash loop waits for the core's deadline (900 s), which resets and so reboots |
| Install command set, `restart.command` and `firmware.reboot_command` unset | Refused at start with status 78: the new image could not be booted |
| The reboot after the install does not happen | The agent starts again on the old image in the same boot; it asks for the reboot again (3 times), then reports a rollback |
| Rollback command fails, or there is neither a rollback command nor a bootloader that rolls back | The new image keeps running unconfirmed, and the core resets it every 900 s until it connects and confirms. The README requires one of the two |

With RAUC and boot counting in the bootloader, each unconfirmed boot lasts
up to `TEDGE_FIRMWARE_CONFIRM_TIMEOUT_S` (900 s) before the core resets,
so the old slot is back after the bootloader's attempts times 900 s (45
minutes with 3 attempts) in the worst case. A shorter
`TEDGE_FIRMWARE_CONFIRM_TIMEOUT_S` is a build option.

A stop of the agent during the install (a service restart, a shutdown)
stops the install command's process group (`tedge_linux_stop_commands()`).
The backend then keeps the `installing` state and parks the download
thread, so neither it nor the core clears anything before the process
exits. At the next start in the same boot, `installing` with `R == V`
cannot tell whether the installer had switched the bootloader (an
installer daemon such as RAUC finishes on its own), so with a reboot
command it is handled as an install whose reboot did not happen: the
agent reboots (at most 3 times), and the version that runs afterwards
decides. Without a reboot command it is cleared, as the old image runs.

The state file's rename and unlink are followed by an `fsync()` of the
firmware directory, so the `installing` state written just before the
installer switches the bootloader survives a power loss. If writing the
`trial` state after a successful install fails, the backend still returns
0: the bootloader is already set to the new image, and the `installing`
state on disk is read as a trial at the new image's start.

A known gap in the core, not changed here: the core deletes its "operation
running" marker only after `tedge_port_fw_request_trial()` returns. Power
lost during the install command therefore leaves both the firmware marker
and the running marker, and after the start the core reports "the device
restarted while the operation was running" rather than the firmware result.
The device is in a consistent state either way. Deleting the running
marker before the call is a core follow-up.

The A/B installers fit as follows; the README shows each:

| Installer | `install_command` | `commit_command` | `rollback_command` |
|---|---|---|---|
| RAUC with bootloader boot counting | `rauc install "$1"` | `rauc status mark-good` | (none: the bootloader falls back) |
| SWUpdate with U-Boot's `bootcount` | `swupdate -i "$1"` | `fw_setenv upgrade_available 0` | (none) |
| A script on a single root file system | `/usr/lib/my-update install "$1"` | `/usr/lib/my-update commit` | `/usr/lib/my-update rollback` |
| A script that swaps files and needs no reboot | `/usr/lib/my-update install "$1"`, with `firmware.reboot_command = none` | `/usr/lib/my-update commit` | `/usr/lib/my-update rollback` |

Requirements the README states:

- `agent.state_dir` must be on storage both slots mount (a data
  partition), or the state and the core's marker are lost in the switch.
- The version source must change with the image (`/etc/os-release` in the
  image, or a `version_command` that reads it). A fixed
  `firmware.version` makes every update look rolled back; `--check`
  warns when `install_command` is set and the version is a fixed string.
- A RAUC system that marks a slot good at every boot (`rauc-mark-good`)
  defeats the rollback; that service must be off so that the commit
  command decides.
- tiny-edge does not check the image's signature. The installer must
  (RAUC bundles and SWUpdate images are signed).

The download path, the HTTP client, and the progress messages are the
core's, as on the other ports. The image is never streamed to the
installer: RAUC and SWUpdate take a file, and a file lets the install be
retried by hand. The image's size is not known at `tedge_port_fw_begin()`,
so the free space cannot be checked before the download; it is logged
instead, and a full disk fails the operation with a clear reason.

The state machine (`src/tedge_fw_state.c`) is pure: it reads the state,
`V`, and the configuration and returns what to do. It is unit-tested
without a device; the command runner is tested with small shell scripts.

### The firmware handler

`firmware.handler` is one program for every step, beside the separate
commands. The alternatives were a workflow engine as in thin-edge.io (a
parser, templates, and a second dialect to maintain, whose steps are
scripts all the same) and an embedded Lua (about 170 KB, a quarter of the
binary, to call command-line installers). The steps and their order are
the agent's, so a user's flow does not need checking, and a script cannot
turn off the deadline.

- **The core gains two optional hooks**, `firmware_request` (before the
  download, on its thread) and `firmware_reason`, and
  `firmware_confirm_check` may return `-EAGAIN`. The port interface and
  the other ports are unchanged.
- **`verify` has a thread of its own.** The confirm hook runs on the
  client's thread, which must keep the session alive. It repeats, since an
  application needs time to start.
- **A refused image does not wait for the deadline.** Its trial boots are
  marked as used up, and the agent resets 5 s after the failure is sent.
- **The reason is a file** (`<state_dir>/firmware/reason`), so the old
  image can report why the new one was rolled back.
- **The last line of output is the reason**, and only that: no control
  flow depends on what a tool prints.
- **Unknown steps pass** (exit 0), so a later agent can add one.
- **The agent downloads the image**, and the installer gets a file, unless
  `firmware.download = proxy`. The image's address needs the device's
  token, which Mender's client and `sysupgrade` cannot send, and which
  should not leave the agent.

### The download proxy

With `firmware.download = proxy` the image is not stored: the install step
gets `http://127.0.0.1:<port>/<128 random bits>/image`, served by
`tedge_fw_proxy.c` while the step runs. One mechanism covers each installer
that takes a URL. The alternatives were the image on the installer's
standard input, which RAUC does not take, and the token on its command
line, which only RAUC takes and every user of the device can read.

- **The core only gains a hook**, `firmware_source`, with which the
  application takes the image's address over and the download is skipped,
  and `keep_alive` in its HTTP client. The proxy uses that client, and
  sends the token by the same rule: to the tenant's hosts only.
- **One thread, one request at a time.** Further connections wait in the
  socket's queue. That bounds the memory to one TLS connection, the one the
  agent's own download would need.
- **The connection to the server stays open** between requests: RAUC reads
  a bundle in many small ranges, and a TLS handshake for each would take
  most of the time. A redirect's target is remembered for the same reason.
- **`Range` is passed on as it is**, and the answer's `Content-Range`,
  `ETag`, and `Last-Modified` passed back. A request without a range is
  sent with `bytes=0-`, since that is how Cumulocity tells the size of a
  chunked binary; the installer gets a plain 200 with a length.
- **A broken transfer is continued** with a range and `If-Range`, and only
  if the server confirms the position and the size. Otherwise the body ends
  short of its length, which every HTTP client reports.
- **Cumulocity serves any single range of a binary** (checked on a tenant:
  the start, the middle, an open end, and the last bytes). It answers 422
  to several ranges in one request; the proxy then asks for everything and
  answers 200, as a server that ignores the header does.

### Firmware version

At start the agent works out the firmware name and version once:
`firmware.version_command` if set, else `firmware.version`, else
`VERSION_ID` from `/etc/os-release`, else the agent's own version; the
name is `firmware.name`, else `ID` from `/etc/os-release`, else
`tiny-edge`. Both go into `tedge_posix_config` (and so into the core's
identity), and the port's running version is the same string, so the core
compares like with like. A version is 1 to 31 characters (the core keeps
32 bytes), and characters outside letters, digits, and `.+-_~` are refused,
since a version is written into the state file. A configured version
that breaks these rules stops the agent with status 78. A
`version_command` that fails is status 75, so the service manager tries
again.

### Shell command and remote access

As on POSIX: `c8y_Command` runs through `popen()` on its own thread, with
`TEDGE_SHELL_COMMAND_TIMEOUT_S` and `TEDGE_SHELL_COMMAND_OUTPUT_BYTES`, and
the core's `tedge_shell_command_allowed()` decides, refusing any command
with `;|&$><` or a backquote before the list is consulted. The Linux build
turns the feature on, and the list comes from `shell.allow`. With no
`shell.allow`, every command is refused with the reason, as with an empty
build-time list.

Commands run through the agent's runner (`run_command`), so a timeout
stops the command's whole process group.

Remote access keeps the build's target policy (`lan` by default). The
agent's `remote_access_allow` hook narrows it with `remote_access.allow`:
a target not in the list is refused, and `none` refuses every target. An
entry matches the host as the operator named it (case ignored) or its
IPv4 address, and the port exactly. The hook cannot allow what the build's
policy refuses. The client resolves to IPv4 only and uses no proxy; the
README says so.

### Security

| Concern | Decision |
|---|---|
| Who the agent runs as | root by default, in the systemd unit and the init script. Restart, firmware install, and most useful shell commands need it, and many small devices have no `sudo`. The README shows a drop-in for a `tiny-edge` user when restart, firmware update, and the shell command are not used |
| Configuration file | Installed 0600, owner root, since it may hold a secret and only the agent reads it (`tiny-edge publish` does not). `--check` and the daemon warn when it holds a secret (`c8y.one_time_password`, `c8y.bootstrap_password`) and its group or others can read it |
| State directory | 0700, the device key 0600, as on POSIX |
| One-time password | Never logged. Wiped from the command line after it is read; `TINY_EDGE_OTP` is removed from the environment; never passed to a restart. Applied with `tedge_set_enroll_otp()` only when its SHA-256 differs from the one stored after the last use (`<state_dir>/otp-applied`, 0600), because applying it discards the certificate. Setting a new password re-onboards the device; leaving the old one in the file does nothing |
| Registration URL | It carries a one-time password, so it is written to `<state_dir>/registration-url` (0600) and the log says where. It is printed only when standard error is a terminal (a person ran the agent by hand) |
| Local socket | 0660, group `local.group`, in a 0750 directory. A sender can only send telemetry: no operations, settings, or files. The parser bounds every field. Answers go only to abstract addresses and never block. No rate limit: a sender in the group can fill the client's telemetry buffer, which drops and counts as for any telemetry |
| Configured commands | Run with `/bin/sh -c` from the root-owned configuration. Nothing from the cloud is put into them: the image path is the agent's own, passed as `$1` |
| Shell command | Off unless `shell.allow` names a prefix; chaining characters always refused |
| Remote access | The build's policy, narrowed by `remote_access.allow` |
| Firmware image | 0600 in a 0700 directory, opened with `O_NOFOLLOW`; deleted after the install. Its signature is the installer's job |
| Log files | Only the configured paths, only regular files, never through a symbolic link |
| Files the agent writes | Its `umask` is 027 and its state directory 0700; every private file is created 0600 with `O_NOFOLLOW` |
| Child processes | No descriptor above 2, default signal actions, an empty signal mask, their own process group |

The systemd unit sets `UMask=0027`, `RuntimeDirectory=tiny-edge`
(0750), `StateDirectory=tiny-edge` (0700), and
`RestartPreventExitStatus=78`. Further hardening (`ProtectSystem=`,
`ProtectHome=`) would break the install command and shell commands, so
the README shows it as an option for devices that use neither.

### Build defaults

`cmake/defaults.cmake` sets these before `ports/posix` reads its options,
as cache defaults the user can still change:

| Option | POSIX default | Linux default | Why |
|---|---|---|---|
| `TEDGE_DEVICE_TYPE` | `thin-edge.io-posix` | `tiny-edge-linux` | Not `thin-edge.io-linux`, which would read as thin-edge.io itself |
| `TEDGE_FIRMWARE_UPDATE` | Not available | `ON` | The firmware backend above |
| `TEDGE_SHELL_COMMAND` | `OFF` | `ON` | The list in the configuration file keeps it closed |
| `TEDGE_SHELL_COMMAND_OUTPUT_BYTES` | 512 | 1024 | More output per command, still within `TEDGE_C8Y_PAYLOAD_BYTES` |
| `TEDGE_HEAP_SIZE` | 16384 | 65536 | A Linux device has the RAM; checked against the measured peak |
| `TEDGE_TELEMETRY_BUFFER_BYTES` | 2048 | 16384 | Bursts from local programs while offline |
| `TEDGE_LOG_UPLOAD_MAX_BYTES` | 8192 | 262144 | Log files are larger; the upload is streamed |
| `TEDGE_LOG_TYPE_SLOTS` | 4 | 8 | The client's log and up to seven files |
| `TEDGE_LOG_LEVEL` | 3 | 3 | `debug` needs a build with 4, which costs size |

`cmake/size.cmake`:

- `CMAKE_BUILD_TYPE` defaults to `MinSizeRel` (`-Os`) when not set.
- `-ffunction-sections -fdata-sections` and `-Wl,--gc-sections` for the
  agent, the library, and the fetched mbedTLS.
- `TEDGE_LINUX_LTO` (off by default) uses `CheckIPOSupported` and is
  skipped with a notice where it is not supported. Measured on aarch64, it
  saves 7,376 B (1%), so neither the default nor the release uses it.
- `TEDGE_LINUX_STRIP` (on) links the binary with `-s`.
- `TEDGE_LINUX_STATIC` links with `-static`. With glibc it warns that
  name resolution in a static glibc binary needs the same glibc at run
  time; musl is the static C library the release uses.

An optimized build turns on `_FORTIFY_SOURCE` where the distribution's
compiler does (Ubuntu, Alpine), which a build without a build type never
did. Two things follow, both found by building in containers:

- glibc marks `getentropy()`, `write()`, `chown()`, and `system()`
  `warn_unused_result`, which a `(void)` cast does not silence in GCC, so
  `-DTEDGE_WERROR=ON` failed. Each call now checks its result:
  `tedge_port_random32()` in the POSIX port uses `tedge_port_random()`
  (and so gets the `/dev/urandom` fallback), the socket set-up logs a
  `chown()` that fails and keeps the socket 0600, and the tests report a
  failed `system()`.
- Alpine's fortify-headers stop mbedTLS's strict C99 sources ("PATH_MAX
  unset"). With GCC on a C library other than glibc, the mbedTLS targets
  are built with `-U_FORTIFY_SOURCE`; the client's code keeps it.

A fetched mbedTLS has its own install rules (headers and libraries).
`ports/linux/CMakeLists.txt` marks its directory `EXCLUDE_FROM_ALL`, so
`cmake --install` installs only the agent's files, and the build makes
only the mbedTLS libraries the client links.

A smaller mbedTLS configuration (TLS 1.2 client, ECDHE with ECDSA and RSA,
AES-GCM, SHA-256 and SHA-384, the P-256 and P-384 curves, X.509) is tried
in task 2.3. It is adopted only if it saves at least 15% of the binary and
the connection tests still pass, since a tenant's chain may need RSA or a
suite that a trimmed build lacks. That would add one generic POSIX option
for an mbedTLS user configuration file.

### Size budget and how it is measured

The size is the stripped, static binary's file size.
`ports/linux/size-budget.txt` lists a limit per target;
`scripts/size-check.sh` compares, writes a Markdown table for the job
summary, and fails when a binary is over. The planned starting limits were
1 MiB (x86_64, aarch64), 0.9 MiB (armv7, armv6), and 1.2 MiB (mipsel).
Measured with zig 0.17.1, every binary was well under them, so the limits
are the measured size plus 10%, so growth is a decision rather than
drift:

| Target | Measured | Limit |
|---|---:|---:|
| x86_64 | 729,392 B | 802,331 B |
| aarch64 | 727,152 B | 799,867 B |
| armv7 | 667,668 B | 734,434 B |
| armv6 | 664,672 B | 731,139 B |
| mipsel | 956,280 B | 1,051,908 B |

After the review fixes, the measured sizes are 731,744 B (x86_64),
729,624 B (aarch64), 669,916 B (armv7), 666,872 B (armv6), and 959,304 B
(mipsel).

The dynamic glibc build on aarch64 is 659,768 B. With all seven optional
features off (firmware update, shell command, log upload, remote access,
configuration management, certificate renewal, parameters), the static
aarch64 binary is 655,688 B: most of the size is mbedTLS and the C library.
The README has the cost of each feature.

Memory is measured, not gated. The smoke test prints `VmRSS` and `VmHWM`;
under QEMU user emulation those are the emulator's, so only native runs
count. On aarch64 in Alpine, after 20 s against an unreachable tenant, the
agent's `Rss` in `smaps_rollup` is 744 KB (`VmRSS` shows 512 KB, since the
kernel updates it in batches). A connected agent, and the client's heap
peak against `TEDGE_HEAP_SIZE`, are measured on a device (task 2.6), as is
`agent_rss_kib` in the vitals.

### Cross-compilation targets

`scripts/build-static.sh <target>...` builds with `zig cc` through
`cmake/zig.cmake`, which generates small `cc`, `ar`, and `ranlib` wrapper
scripts for `zig cc -target <triple>`, `zig ar`, and `zig ranlib` (CMake
needs a single program as the compiler). The toolchain passes its
variables to CMake's `try_compile()` projects through the environment, and
sets `CMAKE_C_COMPILER_AR` so that link-time optimization works. mbedTLS is
fetched and built by the same toolchain. Each binary is written to
`dist/tiny-edge-<version>-<target>` with a size report; `-a` also writes
the release archive.

| Target | zig target | CPU | Devices |
|---|---|---|---|
| `x86_64` | `x86_64-linux-musl` | `baseline` | Industrial PCs, VMs |
| `aarch64` | `aarch64-linux-musl` | `baseline` | Raspberry Pi 3 to 5, i.MX 8, RK3568 |
| `armv7` | `arm-linux-musleabihf` | `generic+v7a+vfp3d16+thumb2` | i.MX 6, AM335x, STM32MP1 |
| `armv6` | `arm-linux-musleabihf` | `arm1176jzf_s` | Raspberry Pi Zero and 1 |
| `mipsel` | `mipsel-linux-musleabi` | `mips32r2`, soft-float | OpenWrt routers (MT7621, MT7628) |
| `mips` | `mips-linux-musleabi` | `mips32r2`, soft-float | Big-endian OpenWrt routers (Atheros/QCA ath79) |

All six build and pass the smoke test under QEMU: the first five under
qemu-user, and `mips` on OpenWrt in `qemu-system-mips` (`mipsel` also on
OpenWrt, in `qemu-system-mipsel`), since qemu-user's
netlink conversion hangs `getifaddrs()` for a big-endian guest on a
little-endian host. `mipsel` first died
with `SIGBUS` when a second message was queued while the agent was
offline: the core's telemetry ring (`core/src/tedge_telemetry.c`) read
and wrote each record's `uint16_t` length through a struct pointer at any
byte offset, which is undefined behavior everywhere and traps on
strict-alignment CPUs. The ring now reads and writes the header with
`memcpy()` (see "Core fixes"), and `mipsel` is a default target, in CI
(through `qemu-mipsel` in an amd64 container, since there are no mipsle
images), and in the release.

Locally (macOS arm64 with zig and Docker), Docker here has no QEMU
`binfmt_misc` handlers, so `linux/arm64` binaries run natively in
`alpine` and the others run with `qemu-<arch>-static` from Debian's
`qemu-user-static`, inside an arm64 container: `--version`, `--check`
with the example configuration, and the smoke test. CI uses
`docker/setup-qemu-action` and `docker run --platform` instead. The
native build and the tests run in `debian:bookworm` (glibc) and `alpine`
(musl).

### Packaging

| File | Installed as |
|---|---|
| The binary | `${CMAKE_INSTALL_BINDIR}/tiny-edge` |
| `packaging/tiny-edge.conf` | `${CMAKE_INSTALL_SYSCONFDIR}/tiny-edge/tiny-edge.conf`, mode 0600, only when no file is there |
| `packaging/tiny-edge.service` | `lib/systemd/system/` (`TEDGE_LINUX_INSTALL_SYSTEMD`) |
| `packaging/tiny-edge.init` | `${CMAKE_INSTALL_SYSCONFDIR}/init.d/tiny-edge` (`TEDGE_LINUX_INSTALL_SYSV`) |

The example configuration lists every key, commented out with its default,
except `restart.command = /sbin/reboot` and
`log.messages = /var/log/messages`, which are set.

The systemd unit: `Type=simple`, `After=network-online.target`,
`Restart=always`, `RestartSec=5`, `RestartPreventExitStatus=78`, and the
directories above. The init script uses `start-stop-daemon` (BusyBox or
Debian's) with `-b -m -p /run/tiny-edge.pid`, and `--syslog`, since a
detached process has nowhere else to log; it has `start`, `stop`,
`restart`, and `status`.

The release attaches, per target, `tiny-edge-<version>-<target>.tar.gz`
holding the binary, the three packaging files, and the README, and one
`tiny-edge-<version>-SHA256SUMS` file, as the `tedge-onboard` jobs do.

The unit leaves `KillMode` at its default (the whole control group), so a
stop also ends a running install or shell command. The init script checks
the configuration with `--check` before it starts the agent, so a
configuration error shows on the console. Checked in containers: the unit
in a systemd container (start, the socket's modes, `SIGSEGV` restarted
after 5 s, `systemctl stop` with status 0, status 78 not restarted), and
the init script with BusyBox's, Debian's, and OpenRC's
`start-stop-daemon` (start, a second start, status, restart, stop, logs to
syslog, a configuration error refused).

### CI

`.github/workflows/linux.yml`, on pull requests and pushes to `main`:

| Job | What it does |
|---|---|
| Native | Ubuntu, GCC and Clang: configure `ports/linux` with `-DTEDGE_WERROR=ON`, build, `ctest`. Then a reduced build (firmware update, shell command, log upload, and remote access off) that must build and pass its tests, and the install rules: `DESTDIR` install, the files and the configuration's mode, a second install that keeps the configuration, and `--check` of the installed configuration |
| Clang 14 | `debian:bookworm` with Clang 14 (Debian 12 and Ubuntu 22.04 ship it): the Linux port built with `-DTEDGE_WERROR=ON` and tested, and the POSIX port built |
| Alpine | The same native build and tests in an `alpine` container (musl), and a `TEDGE_LINUX_STATIC` build with the system's GCC that must have no interpreter |
| Static | A matrix over x86_64, aarch64, armv7, armv6, mipsel, and mips (both run through qemu-user in an amd64 container; `mips` with `--version` and `--check` only, since qemu-user's netlink conversion hangs `getifaddrs()` for big-endian guests; its smoke test runs on OpenWrt 24.10.8 (Malta, big-endian) in `qemu-system-mips` through `tests/openwrt/run.sh`; `mipsel` also runs there, on the little-endian image in `qemu-system-mipsel`): set up zig (pinned to 0.17.1), `build-static.sh <target>`, `size-check.sh` with its table in the job summary, the binary as an artifact, and the smoke step below |
| Smoke (in Static) | The binary in `alpine` for its platform, through QEMU (`docker/setup-qemu-action`): `--version`, `--check` with the example configuration, and `tests/test_smoke.sh` (the daemon against `example.invalid`, `tiny-edge publish` answered, `SIGTERM` ending it with status 0) |

The POSIX workflow gains a step that checks that `TEDGE_FIRMWARE_UPDATE`
without a firmware backend still stops the configuration; the new runtime
fields are covered by the POSIX tests it already runs. The release
workflow gains a `linux-agent` job like the `tedge-onboard` one: it builds
the four targets with `-a`, writes the size table to the job summary
without failing the release, and attaches the archives and the checksums
file.

No job connects to a Cumulocity tenant.

### Testing

| Test | What it covers |
|---|---|
| `test_config` | Comments, `#` inside values, trimming, repeated keys, unknown keys, errors with line numbers, ranges, `log.<type>` (files and commands), flags over the file, `TINY_EDGE_OTP`, the argument wiped, the restart command line without the password in each form, validation (relative paths, socket length, install without a reboot), `firmware.reboot_command`, the remote access decision |
| `test_line` | Each line kind, `@<time>`, every limit (name length, eight values, the JSON length, text length, escaped length, UTF-8, control characters, the value limit on 32-bit and 64-bit), numbers that must be refused, several lines in one datagram checked before any is sent |
| `test_fw_state` | Every row of the start-up table: the format and damaged files, versions, boot counting, the reboot that did not happen and giving up, power loss in each place, the rollback and its bounds, starts without reboots |
| `test_fw_cmd` | The command runner with shell scripts: exit status, `$1` with spaces and `;`, output kept and cut, standard input empty, a timeout that stops a background grandchild, `SIGKILL` for a command that ignores `SIGTERM`, the child's signal mask and ignored signals, no inherited descriptor, output into a file kept to its last bytes |
| `test_fw_e2e` | `firmware.h` driven as the core drives it, with script installers that succeed, fail, time out, and are killed during the install; a commit that fails; a rollback, one that fails, and the bounds; a reboot that does not happen; a damaged state file; refused versions. Restarts are simulated by configuring the backend again |
| `test_log_tail` | The limit, the last lines first, `searchText`, `maximumLines`, a file growing between the two passes, rotation, an empty file, no final newline, a line longer than the limit, `/dev/zero` and a symbolic link refused, a log from a command and its file deleted |
| `test_vitals` | Parsing `/proc` and `/sys` files from fixtures, the old `meminfo`, a missing thermal zone, both measurements fitting the core's buffer with the largest values, and the cap |
| `test_identity` | os-release, the model from the device tree or DMI, interface ranking, a named interface, and a device ID that stays the same when another interface appears |
| `smoke` (`test_smoke.sh`) | The daemon against `example.invalid` with a temporary state directory and socket: `--version`, `--check`, a flag over the file, status 78 with the line named, `publish` answered `ok` and `error 1:`, standard input, `$TINY_EDGE_SOCKET`, status 2 without a daemon, modes, `SIGTERM` and `SIGINT` exit 0 and remove the socket, a stale socket replaced, `SIGTERM` during the interface wait and during the start-up reboot wait, a failed command seen with `SIGCHLD` ignored by the parent, `publish --help`, `--check`'s level name and type; as root, a member of `local.group` may send and another user may not |
| `test_features` | The client's configuration, which the supported-operations message is built from, follows the feature options, on and off (built in the reduced CI build too) |

The POSIX tests gain the run-time allow-list and runner (`test_shell`),
and `log_line` and `log_level` (`test_port`).

On a real Linux device (a Raspberry Pi or a VM, not in CI), before the
README calls the port tested: onboard and connect to a test tenant, the
vitals, log upload, a restart, a shell command, a tunnel, and a firmware
update with a script installer that succeeds, one that fails, and one whose
image cannot connect, ending in a rollback.

### Out of scope compared with thin-edge.io

| thin-edge.io feature | In tiny-edge on Linux |
|---|---|
| Software management (`c8y_SoftwareUpdate`, apt, opkg, apk plugins) | No |
| A local MQTT broker and thin-edge.io's MQTT API | No: the local socket instead, for telemetry only |
| Child devices and services, the entity store | No |
| Plugins, custom operations from files, workflows | No |
| Configuration management of arbitrary files | No: the core has compiled-in types only (`trusted-roots`) |
| Log upload through plugins, journald | Files, and a command's output (`journalctl`) |
| The `tedge` CLI and `tedge config` | `tiny-edge --check` and the configuration file |
| Clouds other than Cumulocity | No |
| Device profiles, availability monitoring per service | No |
| Firmware update | Yes, through commands |
| Restart, shell command, remote access, log upload, telemetry, parameters, certificate renewal | Yes |

### Core fixes

Two bugs the port found are in the core and affect every port, so they
are fixed here, without any Linux code and without an interface change:

- `core/src/tedge_self_params.c`: the `log_level` parameter's default was
  `log_levels[TEDGE_MIN(...)]`, which Clang before 17 refuses as a
  constant initializer (Debian 12 and Ubuntu 22.04 ship Clang 14). The
  default is now chosen by the preprocessor as a string literal. CI builds
  the Linux and POSIX ports with Clang 14 in Debian 12.
- `core/src/tedge_telemetry.c`: the telemetry ring's records were packed
  back to back and read through a `struct` pointer, an unaligned
  `uint16_t` access (undefined behavior; `SIGBUS` on MIPS, and a risk on
  Cortex-M0). The header is now 3 bytes read and written with `memcpy()`,
  so the ring holds the same records in the same space. The `mipsel`
  smoke test in CI covers it.

### Follow-ups (not in this change)

Core changes, each its own change:

- Advertise `c8y_Firmware` only when an installer is configured. Today
  the core advertises a feature that is built in, so a device without a
  handler or `firmware.install_command` fails the operation before the
  download ("firmware update is not configured on this device").
  `--check` and the daemon warn about it.
- Delete the "operation running" marker before
  `tedge_port_fw_request_trial()`, so power lost during the install is
  reported as the firmware result (see "Firmware update").
- Format measurement values as 64-bit integers, so a 32-bit device can
  send values above 21,474,836.
- Exact-match entries in the shell allow-list (a prefix today: `df` also
  allows `dfx`). The README says to write entries with a trailing space
  or a full command.
- Configuration files as configuration types, which needs an API in the
  core for types registered at run time.

In the port:

- A rate limit on the local socket.
- Streaming the image to an installer that reads standard input, for
  devices without room for one image.
- IPv6 and an HTTP proxy, which need the client.

## Risks / Trade-offs

- **[mbedTLS 4.1 cross-built with zig.]** TF-PSA-Crypto's CMake build and
  its assembly may not build for every target. Mitigation: the mipsel and
  armv6 targets are optional; `MBEDTLS_HAVE_ASM` can be turned off per
  target.
- **[`getentropy()` on old kernels.]** musl's `getentropy()` uses the
  `getrandom` system call (Linux 3.17). Mitigation: the POSIX port falls
  back to `/dev/urandom` on `ENOSYS`.
- **[No clock at boot.]** Devices without a real-time clock start in 1970.
  The core waits for a valid time before TLS; NTP is the system's. Builds
  for devices without an NTP client can turn on `TEDGE_SNTP`.
- **[The firmware version source.]** A version that does not change with
  the image makes a good update look rolled back. Mitigation: the
  `--check` warning and the README.
- **[Installers that mark a slot good by themselves.]** They defeat the
  rollback. Mitigation: the README, per installer.
- **[The state directory across an A/B switch.]** It must be on a shared
  partition. Mitigation: the README and the example configuration say so.
- **[A restart command that returns early.]** `reboot` returns before the
  system stops. Mitigation: the wait of `restart.timeout`, then a restart
  of the agent.
- **[A reboot that does not happen after an install.]** The new image
  would never boot. Mitigation: the boot ID tells a reboot from a restart,
  and the agent asks for the reboot again, a bounded number of times.
- **[Running as root.]** A flaw in the agent is a flaw as root.
  Mitigation: the small attack surface (one outbound TLS connection, a
  local socket that takes telemetry only), closed shell defaults, and the
  documented drop-in for a service user.
- **[Size growth.]** Mitigation: the budget in CI.
- **[The device type name.]** The device type is `tiny-edge-linux`, not
  `thin-edge.io-linux` as the other ports' naming would give, so a fleet
  can tell this agent from thin-edge.io on Linux at a glance.
- **[One transfer at a time.]** The core's HTTP client has static buffers,
  so a log upload and a firmware download do not run together. That is the
  core's behavior on every port.

## Review findings

An independent review of the first design raised about 34 findings. Most
are accepted and folded into the sections above: the firmware reboot
command and the check that an install can reboot; boot IDs, the bounded
reboot and rollback retries, and the `rolledback` phase; `tedge_linux_fw_start()`
returning instead of resetting; the commit timeout under the core's wait;
signals through a self-pipe with nothing blocked; the command runner's
clean child state, process group, and `SIGKILL`; units in series names and
the 32-bit value limit; the escaped-length, UTF-8, and JSON-length checks;
the socket's directory rules, stale socket, abstract-only answers, and
non-blocking replies; the one-time password wiped from `argv`, read from
the environment, and filtered from a restart in every form; a kept device
ID with a stable choice of interface; logs from commands; `O_NOFOLLOW` and
regular files only; the `/dev/urandom` fallback; the configuration file's
mode and warning; `--check`'s warnings; `publish` without the
configuration file; the RAUC timing; and the tests for each.

Findings not taken, or taken in part:

| Finding | Decision |
|---|---|
| Pad the second pass of a log read when the file shrank | Not needed: the core already pads a short second pass to the measured length (`tedge_http_upload.c`). The reader still keeps a snapshot, so the bytes match in the usual case |
| Set the client's sockets close-on-exec | Already done by the POSIX port (`tedge_posix_cloexec()` on every socket). The runner also closes every descriptor above 2 in the child |
| Check free space before the download | Not possible: the image's size is not known at `tedge_port_fw_begin()`. The free space is logged and `ENOSPC` gives a clear reason; streaming to the installer is a follow-up |
| Exact-match allow-list entries | A core change; a follow-up. The README documents how to write prefixes safely |
| Rate-limit the local socket | A follow-up. The socket is limited to a group the administrator chooses, and an overfull buffer drops telemetry as it does for any source |
| The "operation running" marker after a power loss during the install | Documented; fixing it is a core change and a follow-up |
| 64-bit values in measurements | A core change and a follow-up; the port refuses what the core cannot format |
| Advertise `c8y_Firmware` only when configured | A core change and a follow-up; warned about at start and by `--check` |
| An OpenWrt `procd` script, packages, `zig` builds, a read-only root file system | Section 2 of the tasks (packaging and builds), not this part |

## Open Questions

Defaults chosen in this change, which the maintainer may want to change:

- `firmware.reboot_command` defaults to `restart.command`, and `none`
  means the installer needs no reboot. An install command with neither is
  a configuration error.
- `firmware.trial_boots` is 1 with reboots (MCUboot's model) and 3 without
  (a crashing agent is restarted quickly by the service manager).
- The configuration file is installed 0600 root:root, not 0640 with a
  group, since `tiny-edge publish` no longer reads it.
- The vitals' series names carry their unit (`memory_available_kib`), and
  so differ from thin-edge.io's names.
- The packaged configuration sets `restart.command = /sbin/reboot`; the
  binary's default is no command.

Still open:

- Whether the smaller mbedTLS configuration is worth it (task 2.3, not
  tried yet).
- (Settled: the core's unaligned telemetry ring is fixed in this change,
  and `mipsel` is back; see "Core fixes".)
