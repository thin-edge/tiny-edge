## ADDED Requirements

### Requirement: tiny-edge builds as a Linux daemon on the POSIX port

`ports/linux/` SHALL build the `tiny-edge` binary with CMake from the
core, the provisioning library's sources as the POSIX port builds them,
the POSIX port's sources, `ports/common/`, and its own sources, through
`ports/posix/CMakeLists.txt`, not copies of them. It SHALL configure only
for Linux. `scripts/check-portability.py` SHALL declare that `linux`
builds on `posix`, and SHALL pass.

#### Scenario: Native build

- **WHEN** `ports/linux` is configured and built on a Linux host with GCC
  or Clang, with glibc or musl
- **THEN** it builds the `tedge` library and the `tiny-edge` binary, and
  `ctest` passes

#### Scenario: Configured for another system

- **WHEN** `ports/linux` is configured on macOS without a Linux toolchain
- **THEN** configuration stops with a message that names the POSIX port
  for that system

#### Scenario: A reduced build

- **WHEN** it is built with firmware update, shell command, log upload,
  and remote access off
- **THEN** it builds, its tests pass, and the client's configuration,
  from which the core builds the supported-operations message, has none of
  those features, so the device advertises none of those operations

### Requirement: The core and other ports stay free of Linux code

The change SHALL NOT add Linux code to `core/`, `provisioning/`, or
`include/tedge/port/`, and SHALL NOT change their interfaces. Linux-only
code SHALL be only in `ports/linux/`. The only core changes SHALL be
portable fixes of bugs that the Linux port found and that affect every
port: the default of the `log_level` parameter as a constant initializer
(Clang before 17 refused it), and the telemetry buffer's records read and
written without unaligned access (strict-alignment CPUs trapped). A
change to `ports/posix/` SHALL be an option that any POSIX system can use,
SHALL keep today's behavior when it is not set, and SHALL be tested set
and unset.

#### Scenario: The diff against main

- **WHEN** the change is complete
- **THEN** `git diff main -- core/ provisioning/ include/tedge/port/`
  holds only those two fixes, in `core/src/tedge_self_params.c` and
  `core/src/tedge_telemetry.c`

#### Scenario: Firmware update in a plain POSIX build

- **WHEN** `ports/posix` is configured on its own with
  `TEDGE_FIRMWARE_UPDATE=ON` and without `TEDGE_POSIX_FIRMWARE_BACKEND`
- **THEN** configuration stops with a message, as it does today

### Requirement: Size-first builds and a size budget

The build SHALL default to `MinSizeRel`, compile with
`-ffunction-sections -fdata-sections`, link with `--gc-sections`, and
strip the binary. `TEDGE_LINUX_LTO` SHALL turn on link-time optimization
where the compiler supports it. `TEDGE_LINUX_STATIC` SHALL link it statically. A script SHALL
cross-compile static musl binaries with `zig cc` for x86_64, aarch64,
armv7 (hard-float), armv6, mipsel, and mips (big-endian). CI
SHALL fail when a binary is larger than its limit in
`ports/linux/size-budget.txt`, and SHALL report each binary's size.

#### Scenario: Cross build

- **WHEN** `scripts/build-static.sh aarch64` runs on a host with zig and
  CMake
- **THEN** it writes a static, stripped `tiny-edge` for aarch64 that runs
  on an aarch64 Linux system with no other files than `/bin/sh`

#### Scenario: Over budget

- **WHEN** a pull request makes a static binary larger than its limit
- **THEN** the CI job fails and names the target, the size, and the limit

### Requirement: Configuration from a file and flags

The agent SHALL read `key = value` settings from
`/etc/tiny-edge/tiny-edge.conf`, or the file named with `-c`. Blank lines
and lines starting with `#` SHALL be ignored, and a `#` later in a line
SHALL be part of the value. Flags SHALL override the file. An unknown key
SHALL be a warning. A malformed line SHALL stop the agent with exit status
78 and a message naming the line. A value the agent cannot use (a relative
path, a number out of range, an install command with no way to reboot, a
local socket inside the state directory)
SHALL stop it with status 78 too. `tiny-edge --check` SHALL print the
settings in effect, with secrets hidden, warn about likely mistakes, and
exit.

#### Scenario: A flag overrides the file

- **WHEN** the file sets `c8y.url = a.example.com` and the agent is
  started with `-t b.example.com`
- **THEN** the client connects to `b.example.com`

#### Scenario: A malformed line

- **WHEN** line 7 of the file has no `=`
- **THEN** the agent exits with status 78 and a message naming line 7, and
  the systemd unit does not restart it

#### Scenario: An install command that cannot boot the new image

- **WHEN** `firmware.install_command` is set and neither
  `restart.command` nor `firmware.reboot_command` is
- **THEN** the agent exits with status 78 and a message that names
  `firmware.reboot_command`

#### Scenario: No file at the default path

- **WHEN** `/etc/tiny-edge/tiny-edge.conf` does not exist and no `-c` is
  given
- **THEN** the agent logs a notice and runs with its defaults and flags

### Requirement: The daemon starts and stops cleanly

The agent SHALL run in the foreground, log to standard error or, with
`agent.log = syslog`, to syslog, and SHALL stop the client with
`tedge_stop()`, remove its socket, and exit with status 0 on `SIGTERM` or
`SIGINT`, also while it waits for a network interface or for the system
to stop it after a reboot command, and SHALL stop the commands it is
running and their process groups. The device ID SHALL stay the same
across starts when it is not configured. The exit status of each command
SHALL be known even when the agent's parent ignored `SIGCHLD`.

#### Scenario: Stopped by the service manager

- **WHEN** systemd stops the service
- **THEN** the agent exits with status 0 within 15 seconds, and the
  socket file is gone

#### Scenario: Stopped while waiting for an interface

- **WHEN** no `device.id` is set, no interface has a MAC address yet, and
  the agent gets `SIGTERM`
- **THEN** it exits with status 0 at once, not after the 60 s wait

#### Scenario: Started with SIGCHLD ignored

- **WHEN** the agent's parent ignores `SIGCHLD` and a command fails
- **THEN** the agent sees the failure, instead of reading it as success

#### Scenario: Another interface appears

- **WHEN** no `device.id` is set, the agent has started once, and a new
  network interface is added before the next start
- **THEN** the agent uses the same device ID as before

### Requirement: The device reports its vitals

The agent SHALL send, every `vitals.interval` seconds (default 300; 0
turns it off), a `device` measurement with `uptime_h`, `load_1m`,
`memory_available_kib`, `memory_used_pct`, `agent_rss_kib`, and, where the
system has a thermal zone, `temperature_c`, and a `disk` measurement with
`free_mib` and `used_pct` for the file system of `vitals.disk`. Every
value SHALL be one the core can format on a 32-bit device.

#### Scenario: The measurements arrive

- **WHEN** the agent is connected with `vitals.interval = 60`
- **THEN** both measurements arrive in Cumulocity every 60 seconds

### Requirement: Log upload of configured files

Each `log.<type> = <path>` SHALL be offered as a log type, and each
`log.<type> = !<command>` as a log type made of the command's output. A
request SHALL receive the newest lines that fit in the upload limit,
filtered by `searchText` and `maximumLines`. Both passes of one request
SHALL send the same bytes even when the file grows between them. Only
regular files SHALL be read, and never through a symbolic link.

#### Scenario: A large file

- **WHEN** an operator requests a 10 MB log file
- **THEN** the upload holds its last lines, up to
  `TEDGE_LOG_UPLOAD_MAX_BYTES`, starting at the beginning of a line

#### Scenario: A path that is not a file

- **WHEN** `log.bad = /dev/zero` is configured
- **THEN** the agent and `--check` warn that it is not a regular file, and
  the type is not offered

#### Scenario: A file replaced by a symbolic link

- **WHEN** a configured log file is replaced by a symbolic link after the
  agent started, and the type is requested
- **THEN** the request fails with a reason, and nothing is read through
  the link

#### Scenario: A log from a command

- **WHEN** `log.journal = !journalctl -n 2000 --no-pager` is configured and
  requested
- **THEN** the upload holds the command's last lines that fit, and the
  command's output file is deleted afterwards

### Requirement: Restart through a configured command

`c8y_Restart` SHALL run `restart.command` when it is set and the agent
SHALL wait up to `restart.timeout` seconds for the system to stop it. When
it is not set, or the command fails or does not stop the agent, the agent
SHALL start again with its own command line, less any one-time password.
The agent SHALL refuse the operation, with the reason, when the command's
program is not executable. The operation SHALL be reported after the
reboot or the new start.

#### Scenario: Reboot

- **WHEN** `restart.command = /sbin/reboot` and an operator restarts the
  device
- **THEN** the device reboots, the agent starts, and the operation is
  reported as successful

#### Scenario: Stopped during the wait

- **WHEN** the restart command succeeded and the system sends `SIGTERM`
  while the agent waits, whether the restart came from an operator or from
  the firmware start-up check
- **THEN** the agent exits with status 0 at once, and after the reboot the
  operation is reported as successful

#### Scenario: No command

- **WHEN** no `restart.command` is set and an operator restarts the device
- **THEN** the agent starts again without a reboot, and the operation is
  reported as successful

### Requirement: Firmware update through install, commit, and rollback commands

The port SHALL implement `include/tedge/port/firmware.h`: write the image
to a file under `firmware.image_dir`, run `firmware.install_command` with
the image's path as `$1` when the core asks for a trial, keep the trial in
a state file in the state directory, run `firmware.reboot_command` to boot
the new image, run `firmware.commit_command` when the core confirms, and
run `firmware.rollback_command`, when set, once an unconfirmed image has
booted more than `firmware.trial_boots` times. Retries of the reboot and of
the rollback SHALL be bounded. The core's flow SHALL be kept: a new image
is kept only once it confirms itself, and an image that does not confirm
is rolled back and the operation reported as failed.

#### Scenario: A good image

- **WHEN** an operator installs a new image, the install command exits
  with 0, the device restarts into it, it connects, and the commit command
  exits with 0
- **THEN** the operation succeeds and the twin shows the new version

#### Scenario: The install command fails

- **WHEN** the install command exits with a status other than 0, or runs
  longer than `firmware.install_timeout`
- **THEN** the operation fails with the last line the command printed, or
  how it ended (`install failed: ...`), the agent's log (the `tedge-log`
  type) holds all of the output, the device does not restart, the image
  file is deleted, and the old version keeps running

#### Scenario: The new image does not confirm

- **WHEN** the new image starts but does not connect within
  `TEDGE_FIRMWARE_CONFIRM_TIMEOUT_S`, or its commit command fails
- **THEN** the device restarts, the bootloader or the rollback command
  brings the old image back, and the old image reports the operation as
  failed, rolled back

#### Scenario: Power lost during the install

- **WHEN** the device loses power while the install command runs and
  comes back on the old image
- **THEN** the firmware state is cleared and the operation is reported as
  failed

#### Scenario: The agent is stopped during the install

- **WHEN** the agent is stopped while the install command runs, with a
  reboot command configured, and starts again in the same boot
- **THEN** it stops the install command's process group on the way out,
  keeps the firmware state and the core's marker, and its next start
  reboots the device; after the reboot a new image is on trial and
  confirmed or rolled back as usual, the twin shows the version that runs,
  and the operation is reported as failed, since the agent stopped while
  it ran

#### Scenario: The trial state cannot be written

- **WHEN** the install command succeeded but writing the trial state fails
- **THEN** the update goes on (the state written before the install is
  read as a trial by the new image), and the error is logged

#### Scenario: The reboot does not happen

- **WHEN** the install command succeeds but the reboot command fails, so
  the agent starts again in the same boot on the old image
- **THEN** the agent runs the reboot command again, at most 3 times, and
  then reports the update as rolled back

#### Scenario: Not configured

- **WHEN** neither `firmware.handler` nor `firmware.install_command` is set
  and an operator installs an image
- **THEN** the operation fails before the download, saying that firmware
  update is not configured on the device; the agent and `--check` warn
  about it at start

### Requirement: One handler script can run every firmware step

When `firmware.handler` is set, the agent SHALL run it for each step of an
update, with the step as `$1` (`check`, `install`, `verify`, `commit`,
`rollback`) and the versions, the image, and the contract's version in
`TINY_EDGE_*` environment variables. It SHALL refuse a configuration that
also sets the install, commit, or rollback command. It SHALL NOT run a
handler that a user other than root or the agent's own can change. The
last line a failed step printed SHALL be the operation's failure reason,
as valid UTF-8. The confirm deadline, the reboots, and the limits on
retries SHALL stay with the agent.

#### Scenario: The check refuses

- **WHEN** an operator installs an image and the `check` step exits with a
  status other than 0
- **THEN** the operation fails with the step's reason, and nothing is
  downloaded

#### Scenario: The application starts slowly

- **WHEN** the new image reaches Cumulocity and `verify` fails at first,
  and passes within `firmware.verify_timeout`
- **THEN** the `commit` step runs and the operation succeeds; until then
  the agent refuses a restart and another firmware update

#### Scenario: The new image is not healthy

- **WHEN** `verify` still fails at the end of `firmware.verify_timeout`
- **THEN** the operation fails with the reason, the agent restarts the
  device at once rather than at the confirm deadline, the next start of
  the new image runs `rollback` whatever trial boots are left, and the old
  image keeps running

### Requirement: The installer can stream the image without the token

With `firmware.download = proxy`, the agent SHALL NOT store the image, and
SHALL give the install step an address on the loopback interface that is
random, new for each update, and served only while the step runs. It SHALL
answer GET and HEAD, pass `Range` and `If-Range` on to the server and the
answer's `Content-Range`, `ETag`, and `Last-Modified` back, and add the
tenant's token to requests to the tenant's hosts only.

#### Scenario: A part of the image

- **WHEN** the installer asks for `bytes=100-299`
- **THEN** it gets a 206 with those 200 bytes and a `Content-Range` with the
  image's size

#### Scenario: The connection to the server breaks

- **WHEN** the connection to the server breaks in the middle of a transfer
- **THEN** the agent asks for the rest, if it is still the same image, and
  the installer gets the whole body; after 5 tries without progress the
  body ends short, and the operation fails with the cause

#### Scenario: Another program finds the port

- **WHEN** a request does not have the update's address
- **THEN** the answer is 404, and nothing is sent to the server

### Requirement: An OpenWrt update keeps the device's identity

The `firmware-openwrt` handler SHALL refuse an update whose flash would
remove the device's key and certificate.

#### Scenario: OpenWrt would lose the device's identity

- **WHEN** `firmware-openwrt` is the handler, and `sysupgrade` would not
  keep `/etc/tiny-edge`
- **THEN** the `check` step fails, saying so, and nothing is downloaded or
  flashed

### Requirement: Local programs send telemetry through a socket

The agent SHALL listen on a Unix datagram socket at `local.socket`
(default `/run/tiny-edge/tiny-edge.sock`), mode 0660, group
`local.group`, and SHALL accept the `measurement`, `event`, `alarm`, and
`clear` lines of the design's format. It SHALL answer a sender that has an
abstract address with `ok` or `error <line>: <reason>`, without blocking,
and SHALL send none of a datagram's lines when one of them is malformed.
When the client's telemetry buffer fills while a datagram's lines are
sent, the lines before the refused one SHALL be kept and the answer SHALL
name the refused line.
`tiny-edge publish` SHALL
send a line and exit with 0 when it was accepted, 1 when it was refused,
and 2 when no agent answered. The socket SHALL accept nothing other than
telemetry.

#### Scenario: A measurement from a script

- **WHEN** a member of `local.group` runs
  `tiny-edge publish measurement env temperature=21.5`
- **THEN** the command exits with 0 and the measurement arrives in
  Cumulocity

#### Scenario: A malformed line

- **WHEN** a sender sends `measurement env temperature=hot`
- **THEN** it gets `error 1:` with the reason, and nothing is sent to the
  cloud

#### Scenario: Text the core cannot hold

- **WHEN** a sender sends an alarm whose text, escaped for JSON, is longer
  than the core's buffer, or text that is not valid UTF-8
- **THEN** the line is refused with the reason, instead of being cut

#### Scenario: Not allowed

- **WHEN** a user who is not in `local.group` and is not the agent's user
  runs `tiny-edge publish`
- **THEN** the send is refused by the system's permissions

### Requirement: Shell command and remote access follow the configuration

The shell command (`c8y_Command`) SHALL run only commands that start with
a prefix in `shell.allow`; with no `shell.allow` it SHALL refuse every
command with the reason. Commands with characters that can chain another
command SHALL always be refused. Remote access SHALL refuse targets that
the build's policy refuses, and, when `remote_access.allow` is set, every
target not in it.

#### Scenario: No allow-list

- **WHEN** no `shell.allow` is set and an operator sends `uptime`
- **THEN** the operation fails and the reason says the device's
  allow-list is empty

#### Scenario: Narrowed remote access

- **WHEN** `remote_access.allow = 127.0.0.1:22` and an operator opens a
  tunnel to `192.168.1.10:80` on the device's LAN
- **THEN** the tunnel is refused

### Requirement: Secrets and files are protected

The state directory SHALL be mode 0700 and the device key 0600. A
one-time password SHALL NOT be logged, SHALL NOT stay visible in the
process's command line, SHALL NOT be passed to a restart, and SHALL be
applied only when it differs from the last one applied. The registration URL SHALL be written
to a file readable by the agent's user only, not to the log. The agent
SHALL warn when its configuration file holds a secret and is readable by
other users.

#### Scenario: The same one-time password at every start

- **WHEN** the configuration keeps `c8y.one_time_password` after the
  device has enrolled, and the agent starts again
- **THEN** the device keeps its certificate and connects without
  enrolling again

#### Scenario: The password on the command line

- **WHEN** the agent is started with `--one-time-password=<otp>`
- **THEN** `ps` shows the argument wiped, and a restart starts the agent
  without it

### Requirement: Packaging and service files

`cmake --install` SHALL install the binary, the example configuration
(without replacing an existing one), the systemd unit, and, when asked,
the SysV and BusyBox init script. The release SHALL attach an archive per
static target with the binary and these files, and a checksum file.

#### Scenario: Installed on a systemd device

- **WHEN** the release archive is unpacked, the files are installed, and
  the service is enabled
- **THEN** the agent starts at boot, its state is in
  `/var/lib/tiny-edge`, its socket in `/run/tiny-edge`, and systemd
  restarts it after any exit except status 78 or a stop by systemd

#### Scenario: Installed on a BusyBox device

- **WHEN** the init script is installed in `/etc/init.d` and started
- **THEN** the agent runs in the background and logs to syslog

### Requirement: CI keeps the port building

CI SHALL build `ports/linux` natively with glibc and musl and run its
tests, cross-build the static targets, check their sizes, run each under
QEMU with a smoke test (version, configuration check, a local publish
answered `ok`, a clean stop), and keep the binaries as artifacts. CI SHALL
NOT connect to a Cumulocity tenant.

#### Scenario: A change to the core

- **WHEN** a pull request changes `core/`, `ports/posix/`,
  `ports/common/`, or `ports/linux/`
- **THEN** the Linux workflow runs and fails the pull request if a build,
  a test, a size check, or a smoke test fails
