# tiny-edge Linux port

`tiny-edge` is a small, standalone device-management agent for Linux
devices that have too little room for thin-edge.io. It is one static binary
of about 700 KB, with no broker, no runtime, and no packages to install. It
connects the device to Cumulocity and offers telemetry, device vitals, log
upload, restart, firmware update, a cloud shell, and remote access.

It does less than thin-edge.io: see
[What it does not do](#what-it-does-not-do). Where thin-edge.io fits, use
thin-edge.io.

The port builds on the [POSIX port](../posix/README.md): the `tedge` client
library is the POSIX port's, with a firmware backend added. This directory
holds that backend, the agent, the packaging, and the build scripts.

## Quick start

```sh
# A static binary for the device (aarch64 here), built with zig:
ports/linux/scripts/build-static.sh aarch64
scp ports/linux/dist/tiny-edge-*-aarch64 root@device:/usr/bin/tiny-edge

# On the device:
mkdir -p /etc/tiny-edge
cat > /etc/tiny-edge/tiny-edge.conf <<EOF
c8y.url = example.cumulocity.com
restart.command = /sbin/reboot
EOF
chmod 600 /etc/tiny-edge/tiny-edge.conf
tiny-edge
```

On the first start, the agent generates the device key and writes a
registration URL to `/var/lib/tiny-edge/registration-url`. Open it to
register the device in Cumulocity. The agent then enrolls, stores its
certificate, and connects. Later starts connect at once. A device
registered beforehand gets its one-time password with `-o` or
`c8y.one_time_password`, and needs no URL.

Cumulocity offers firmware update for the device in every build that has
it, but each request fails until `firmware.handler` or
`firmware.install_command` is set (see
[Firmware update](#firmware-update)). The agent warns about it at start.

To try the agent without a device, run it in Docker against your tenant,
firmware update included:

```sh
ports/linux/examples/docker/run.sh example.cumulocity.com my-device-01
```

[examples/](examples/README.md) explains what to try, and holds firmware
update configurations for RAUC, SWUpdate, Rugix, and an application
directory with two slots. To run it on a Mac without Docker, see
[On macOS](#on-macos).

## Build

### Native

The port is a CMake project for Linux. It needs CMake 3.20, a C11 compiler
(GCC or Clang), and pthreads. mbedTLS is found or fetched as on
[POSIX](../posix/README.md#mbedtls).

```sh
cmake -S ports/linux -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
ctest --test-dir build
```

This builds the `tiny-edge` binary and the port's tests.

The build is size-first ([cmake/size.cmake](cmake/size.cmake)):

| Option | Default | |
|---|---|---|
| `CMAKE_BUILD_TYPE` | `MinSizeRel` | `-Os` |
| (always) | | `-ffunction-sections -fdata-sections` and `--gc-sections`, for the agent, the library, and mbedTLS |
| `TEDGE_LINUX_STRIP` | `ON` | Links with `-s` |
| `TEDGE_LINUX_STATIC` | `OFF` | Links with `-static`. With glibc, CMake warns: a static glibc binary still needs the same glibc for name resolution. Use musl |
| `TEDGE_LINUX_LTO` | `OFF` | Link-time optimization, where the compiler has it |

The client's options are the [POSIX port's](../posix/README.md#options),
with these Linux defaults ([cmake/defaults.cmake](cmake/defaults.cmake)):

| Option | POSIX | Linux |
|---|---|---|
| `TEDGE_DEVICE_TYPE` | `thin-edge.io-posix` | `tiny-edge-linux` |
| `TEDGE_FIRMWARE_UPDATE` | Not available | `ON` |
| `TEDGE_SHELL_COMMAND` | `OFF` | `ON`, closed until `shell.allow` names a command |
| `TEDGE_SHELL_COMMAND_OUTPUT_BYTES` | 512 | 1024 |
| `TEDGE_HEAP_SIZE` | 16384 | 65536 |
| `TEDGE_TELEMETRY_BUFFER_BYTES` | 2048 | 16384 |
| `TEDGE_LOG_UPLOAD_MAX_BYTES` | 8192 | 262144 |
| `TEDGE_LOG_TYPE_SLOTS` | 4 | 8 |
| `TEDGE_REMOTE_ACCESS_MAX_SESSIONS` | 1 | 10 |

### On macOS

The agent also builds and runs on macOS, to try it and to develop it on a
Mac. Devices run Linux: the macOS build is not a product. It needs the
Xcode command line tools and CMake.

```sh
cmake -S ports/linux -B build-macos
cmake --build build-macos
ctest --test-dir build-macos
```

Run it as your own user, with the state and the socket somewhere you can
write:

```sh
mkdir -p ~/.tiny-edge
cat > ~/.tiny-edge/tiny-edge.conf <<EOF
agent.state_dir = $HOME/.tiny-edge/state
local.socket = $HOME/.tiny-edge/run/tiny-edge.sock
EOF
build-macos/tiny-edge -c ~/.tiny-edge/tiny-edge.conf -t example.cumulocity.com
```

Then open the registration URL in `~/.tiny-edge/state/registration-url`,
and send telemetry from another terminal:

```sh
TINY_EDGE_SOCKET=~/.tiny-edge/run/tiny-edge.sock build-macos/tiny-edge publish 'measurement env temperature=21.5'
```

What differs from Linux:

| | macOS |
|---|---|
| Device ID | From the MAC address of `en0` (through `getifaddrs()`), as `tedge-<mac>` |
| Vitals | Load and uptime from the kernel, and the disk; no memory or temperature |
| `tiny-edge publish` | Its answer socket is a path in a private directory under `/tmp`, removed at exit, since macOS has no abstract socket addresses. The agent answers path addresses only on macOS |
| Linking | `-dead_strip` instead of `--gc-sections`; `TEDGE_LINUX_STATIC` is refused |
| Restart, firmware update | As on Linux. Without `restart.command`, a restart starts the agent again. Do not set it to reboot your Mac |

### Cross builds

[scripts/build-static.sh](scripts/build-static.sh) builds static musl
binaries with [zig](https://ziglang.org) (tested with 0.17.1), which brings
clang, lld, and musl for every target in one download. It works on Linux
and macOS.

```sh
ports/linux/scripts/build-static.sh                  # every target
ports/linux/scripts/build-static.sh aarch64 armv7    # some
ports/linux/scripts/build-static.sh -o out -DTEDGE_REMOTE_ACCESS=OFF armv7
```

Each binary is `dist/tiny-edge-<version>-<target>`. `-a` also writes an
archive with the binary, the packaging files, and this README. `-l` turns on
link-time optimization.

| Target | zig target | CPU | Devices |
|---|---|---|---|
| `x86_64` | `x86_64-linux-musl` | `baseline` | Industrial PCs, VMs |
| `aarch64` | `aarch64-linux-musl` | `baseline` | Raspberry Pi 3 to 5, i.MX 8, RK3568 |
| `armv7` | `arm-linux-musleabihf` | ARMv7-A, Thumb-2, VFPv3-D16 | i.MX 6, AM335x, STM32MP1 |
| `armv6` | `arm-linux-musleabihf` | `arm1176jzf_s` | Raspberry Pi Zero and 1 |
| `mipsel` | `mipsel-linux-musleabi` | `mips32r2`, soft-float | OpenWrt routers (MT7621, MT7628). Also tested on OpenWrt in a full-system emulator |
| `mips` | `mips-linux-musleabi` | `mips32r2`, soft-float | Big-endian OpenWrt routers (Atheros/QCA ath79). Tested on OpenWrt in a full-system emulator: see below |

#### On OpenWrt, for MIPS

Under qemu-user, `getifaddrs()` never returns for a big-endian program on a
little-endian host: qemu converts the kernel's netlink reply wrongly (a
ten-line program that only calls `getifaddrs()` hangs the same way, and
works as `mipsel`). So the `mips` binary gets its smoke test on a whole
system instead: OpenWrt's big-endian Malta image in `qemu-system-mips`.
`mipsel` runs on OpenWrt's little-endian Malta image in
`qemu-system-mipsel` as well, so both run on OpenWrt's own kernel, C
library, and BusyBox, as on a router.

```sh
ports/linux/scripts/build-static.sh mips mipsel
ports/linux/tests/openwrt/run.sh ports/linux/dist/tiny-edge-*-mips
ports/linux/tests/openwrt/run.sh ports/linux/dist/tiny-edge-*-mipsel
```

The script reads the byte order from the binary, downloads the matching
OpenWrt 24.10.8 kernel once (27 MB, checked against its SHA-256) into
`ports/linux/dist/openwrt`, adds the binary and
the smoke test to its initramfs, runs the test at the end of boot, and
powers off: about 40 seconds. It needs `qemu-system-mips` or
`qemu-system-mipsel`, and `cpio` (`brew install qemu` on macOS;
`apt install qemu-system-mips cpio` on Debian or Ubuntu, which has both),
no root, and no network in the guest. CI runs it in the `mips` and
`mipsel` jobs.

[cmake/zig.cmake](cmake/zig.cmake) is the toolchain file the script uses,
for a build of your own:

```sh
cmake -S ports/linux -B build-armv7 \
  -DCMAKE_TOOLCHAIN_FILE=ports/linux/cmake/zig.cmake \
  -DTEDGE_ZIG_TARGET=arm-linux-musleabihf -DTEDGE_ZIG_CPU=generic+v7a+vfp3d16+thumb2 \
  -DTEDGE_LINUX_STATIC=ON -DTEDGE_LINUX_TESTS=OFF
```

### Sizes

Stripped static binaries, built with `build-static.sh` (zig 0.17.1, musl,
`MinSizeRel`), version 0.11.0:

| Target | Bytes |
|---|---:|
| `x86_64` | 748,112 |
| `aarch64` | 745,872 |
| `armv7` | 685,836 |
| `armv6` | 682,792 |
| `mipsel` | 980,168 |
| `mips` | 978,200 |

For comparison, on aarch64 the dynamic glibc build is about 660 KB with
Debian 12's GCC and 724 KB with Ubuntu 24.04's (which turns on
`_FORTIFY_SOURCE`), and needs glibc on the device. A static build with
Alpine's GCC (`TEDGE_LINUX_STATIC=ON`) is 789,416 bytes: zig's clang makes
smaller code. Most of the binary is mbedTLS
and the C library: turning every optional feature off saves about 10%.

What each feature costs, on `aarch64` (static, measured together on one
earlier build, so the default here differs from the table above by a few
bytes):

| Build | Bytes | Saved |
|---|---:|---:|
| Default | 726,960 | |
| `TEDGE_LINUX_LTO=ON` | 719,584 | 7,376 |
| `TEDGE_FIRMWARE_UPDATE=OFF` | 717,232 | 9,728 |
| `TEDGE_SHELL_COMMAND=OFF` | 719,808 | 7,152 |
| `TEDGE_LOG_UPLOAD=OFF` | 719,536 | 7,424 |
| `TEDGE_REMOTE_ACCESS=OFF` | 714,376 | 12,584 |
| `TEDGE_CONFIG_MGMT=OFF` | 716,400 | 10,560 |
| `TEDGE_CERT_RENEWAL=OFF` | 724,088 | 2,872 |
| `TEDGE_PARAMETERS=OFF` | 715,184 | 11,776 |
| All seven features above off | 655,688 | 71,272 |
| All seven off, with LTO | 649,728 | 77,232 |

[size-budget.txt](size-budget.txt) holds a limit per target, the measured
size plus 10%. CI fails a pull request whose binary is over its limit
([scripts/size-check.sh](scripts/size-check.sh)).

Memory: on aarch64 in Alpine, the agent's resident set is about 740 KB
(`Rss` in `smaps_rollup`) after 20 s of trying to reach an unreachable
tenant, with three threads. A connected agent holds a TLS session more;
that is still to be measured on a device.

## Install

```sh
cmake -S ports/linux -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
sudo cmake --install build
```

| File | Installed as |
|---|---|
| The binary | `/usr/bin/tiny-edge` |
| [packaging/tiny-edge.conf](packaging/tiny-edge.conf) | `/etc/tiny-edge/tiny-edge.conf`, mode 0600, only when there is none |
| [packaging/tiny-edge.service](packaging/tiny-edge.service) | `/usr/lib/systemd/system/tiny-edge.service` (`TEDGE_LINUX_INSTALL_SYSTEMD`, on) |
| [packaging/tiny-edge.init](packaging/tiny-edge.init) | `/etc/init.d/tiny-edge` (`TEDGE_LINUX_INSTALL_SYSV`, off) |

`DESTDIR` stages the install for a package or an image. An install never
replaces an existing configuration.

To install a release archive by hand:

```sh
tar -xzf tiny-edge-<version>-<target>.tar.gz
cd tiny-edge-<version>-<target>
install -m 0755 tiny-edge /usr/bin/tiny-edge
install -d -m 0755 /etc/tiny-edge
[ -f /etc/tiny-edge/tiny-edge.conf ] || install -m 0600 tiny-edge.conf /etc/tiny-edge/
# systemd:
install -m 0644 tiny-edge.service /lib/systemd/system/
systemctl daemon-reload && systemctl enable --now tiny-edge
# or SysV and BusyBox init:
install -m 0755 tiny-edge.init /etc/init.d/tiny-edge
/etc/init.d/tiny-edge start
```

For a Yocto image, use the layer in [yocto/](yocto/README.md).

### systemd

The unit runs the agent as root, restarts it 5 s after it ends, and does
not restart it after status 78 (a configuration error; `tiny-edge --check`
says why). It sets `UMask=0027` and creates `/run/tiny-edge` (0750) and
`/var/lib/tiny-edge` (0700). The agent logs to standard error, which
journald keeps:

```sh
journalctl -u tiny-edge -f
```

### SysV and BusyBox init

The init script runs the agent with `start-stop-daemon` (BusyBox's,
Debian's, or OpenRC's), with a PID file in `/run/tiny-edge.pid`, and logs to syslog.
It checks the configuration before it starts the agent. It has `start`,
`stop`, `restart`, and `status`. Extra flags go in `TINY_EDGE_OPTS` in
`/etc/default/tiny-edge`.

## Run

```
tiny-edge [options]
tiny-edge publish [-s socket] <line...>
```

| Flag | Setting | |
|---|---|---|
| `-c`, `--config` | | The configuration file (default `/etc/tiny-edge/tiny-edge.conf`) |
| `-s`, `--state-dir` | `agent.state_dir` | |
| `-t`, `--tenant` | `c8y.url` | |
| `-o`, `--one-time-password` | `c8y.one_time_password` | For setting a device up by hand. `TINY_EDGE_OTP` works too |
| `-d`, `--device-id` | `device.id` | |
| `-i`, `--interface` | `device.interface` | |
| `-l`, `--log-level` | `agent.log_level` | |
| `--syslog` | `agent.log = syslog` | |
| `--check` | | Prints the settings in effect, with warnings, and exits |
| `--version` | | Prints the version and exits |
| `-h`, `--help` | | Prints the flags and exits |

The agent runs in the foreground. `SIGTERM` and `SIGINT` stop it cleanly,
with status 0, also while it waits for a network interface or for the
system to stop it after a reboot command. A command still running (an
install, a shell command) is stopped with it: its process group gets
`SIGTERM`, then `SIGKILL` 2 s later. `SIGHUP` is ignored.

| Status | |
|---|---|
| 0 | Stopped by `SIGTERM` or `SIGINT` |
| 75 | A temporary failure, such as no network interface yet: start it again |
| 78 | The configuration has an error: the message names the file and line |

## Configuration

One setting per line, `key = value`. A line whose first character (after
spaces) is `#` is a comment; a `#` later in a line is part of the value, so
a command may hold one. There is no quoting. A key given twice keeps the
last value. An unknown key is a warning. Flags win over the file.
[packaging/tiny-edge.conf](packaging/tiny-edge.conf) lists every key.

| Key | Default | |
|---|---|---|
| `agent.state_dir` | `/var/lib/tiny-edge` | The settings, device key, certificate, and firmware state. Mode 0700 |
| `agent.log_level` | `info` | `error`, `warning`, `info`, or `debug` |
| `agent.log` | `stderr` | `stderr` or `syslog` (facility `daemon`) |
| `c8y.url` | The build's `TEDGE_C8Y_URL` | The tenant's host |
| `c8y.one_time_password` | (none) | Applied once. A new value registers the device again |
| `c8y.bootstrap_user`, `c8y.bootstrap_password` | (none) | Builds with `TEDGE_AUTH=bootstrap` only |
| `device.id` | Made from a MAC the first time, then kept in `<state_dir>/device-id` | The external ID |
| `device.name` | The external ID | |
| `device.type` | `tiny-edge-linux` | |
| `device.interface` | A physical wired interface, then wireless | Its MAC makes the device ID the first time |
| `vitals.interval` | `300` | Seconds between vitals, 10 to 86400; `0` turns them off |
| `vitals.disk` | `agent.state_dir` | The path whose file system the `disk` measurement describes |
| `log.<type>` | (none) | A file offered as a log type, or `!command` for a command's output. Up to `TEDGE_LOG_TYPE_SLOTS` - 1 (seven by default) |
| `restart.command` | (none) | Run for a restart, for example `/sbin/reboot` |
| `restart.timeout` | `120` | Seconds to wait for the system to stop the agent after the restart command, 1 to 3600 |
| `firmware.name` | `ID` from `/etc/os-release` | |
| `firmware.version` | `VERSION_ID` from `/etc/os-release` | |
| `firmware.version_command` | (none) | Its first line of output is the version |
| `firmware.handler` | (none) | One script for every step, instead of the three commands below. An absolute path, without arguments |
| `firmware.download` | `file` | `proxy`: the installer reads the image from a local address, and it is never stored (see [Who downloads the image](#who-downloads-the-image)) |
| `firmware.verify_timeout` | `120` | Seconds the handler's `verify` may keep failing, 1 to 600 |
| `firmware.install_command` | (none: updates fail) | Installs the image, which is `$1` |
| `firmware.install_timeout` | `1800` | Seconds, 10 to 86400 |
| `firmware.commit_command` | (none) | Confirms the running image. 20 s limit |
| `firmware.rollback_command` | (none: the bootloader rolls back) | 300 s limit |
| `firmware.reboot_command` | `restart.command` | Boots the new image. `none`: the installer needs no reboot |
| `firmware.trial_boots` | `1`, or `3` with `reboot_command = none` | Unconfirmed boots before a rollback, 1 to 100 |
| `firmware.image_dir` | `<state_dir>/firmware` | Needs room for one image |
| `shell.allow` | (none: every command is refused) | Command prefixes, comma-separated |
| `remote_access.allow` | (none: the build's policy) | `host:port` targets, comma-separated, or `none` |
| `local.socket` | `/run/tiny-edge/tiny-edge.sock` | Empty turns it off |
| `local.group` | `tiny-edge` | The group that may send to the socket |

Paths must be absolute. Durations are whole seconds.

Every configured command runs as `/bin/sh -c '<command>' tiny-edge <arg>`,
so an argument (the image's path) is `$1` and is never parsed by the shell.
A command gets standard input from `/dev/null`, its own process group, no
open files of the agent's, and default signal handling. Its output goes to
the agent's log. At its time limit, its whole process group gets `SIGTERM`,
then `SIGKILL` 2 s later.

## Device vitals

Every `vitals.interval` seconds, two measurements. The unit is in the
series name:

| Type | Series | Source |
|---|---|---|
| `device` | `uptime_h` | `/proc/uptime`, in hours |
| `device` | `load_1m` | `/proc/loadavg` |
| `device` | `memory_available_kib`, `memory_used_pct` | `/proc/meminfo` |
| `device` | `agent_rss_kib` | `/proc/self/statm` |
| `device` | `temperature_c` | `/sys/class/thermal/thermal_zone0/temp`, when there is one |
| `disk` | `free_mib`, `used_pct` | `statvfs()` of `vitals.disk` |

These differ from thin-edge.io's names. The client's own health measurement
is sent as on every port.

## Log upload

Each `log.<type>` is a log type in Cumulocity, beside the client's own log
(`tedge-log`):

```
log.messages = /var/log/messages
log.journal = !journalctl -n 2000 --no-pager
```

The agent sends the newest lines that fit in `TEDGE_LOG_UPLOAD_MAX_BYTES`
(256 KiB). `searchText` keeps the lines that contain it, and
`maximumLines` keeps the last that many. `dateFrom` and `dateTo` are
ignored, since log lines have no common time format. Only regular files
are read, never through a symbolic link. A path that is not a regular file
(such as `/dev/zero`) or is a symbolic link is not offered: the agent and
`--check` warn about it. A file replaced by one later makes its request
fail. A command runs for at most 30 s,
and its output is kept in the state directory until it is sent.

## Local telemetry

Programs on the device send telemetry to a Unix datagram socket, by
default `/run/tiny-edge/tiny-edge.sock`, without an MQTT broker. A
datagram holds one or more lines, at most 2048 bytes:

```
measurement [@<time>] <type> <series>=<number> [<series>=<number> ...]
event [@<time>] <type> <text>
alarm <severity> <type> <text>
clear <type>
```

| Part | Rule |
|---|---|
| `<type>`, `<series>` | 1 to 39 letters, digits, `_`, or `-` |
| `<number>` | A decimal number. At most 8 per measurement. Below 21,474,836 in size on a 32-bit device (the client formats values through a `long`) |
| `<severity>` | `critical`, `major`, `minor`, or `warning` |
| `<text>` | The rest of the line: 1 to 128 bytes of UTF-8, no control characters. It must also fit the client's message once quotes and backslashes are escaped, so a text full of them can be refused |
| `@<time>` | Unix time in seconds from 2000 to 2100, optional. Alarms have none |
| A measurement | Must fit one client message (about 220 bytes of JSON): 8 series with long names may not. Use fewer or shorter series |
| Blank lines, `#` lines | Ignored |

Every line of a datagram is checked before any is sent, so a datagram
with a bad line is refused whole. One exception: if the client's
telemetry buffer fills while the lines are sent (it is offline and full of
events), the lines before that one are kept, and the answer names the
line that was not.

`tiny-edge publish` sends lines and prints the agent's answer:

```sh
tiny-edge publish measurement env temperature=21.5 humidity=40
tiny-edge publish event door_open Door opened by the service technician
tiny-edge publish alarm major disk_full The data partition is 95% full
tiny-edge publish clear disk_full
printf 'measurement env temperature=21.5\nevent boot Booted\n' | tiny-edge publish -
```

It exits with 0 when the agent took the lines, 1 when it refused them
(with the reason, such as `error 1: a value must be a decimal number`),
and 2 when no agent answered. `-s` or `TINY_EDGE_SOCKET` names another
socket.

Any datagram sender works, for example `socat`:

```sh
echo 'measurement env temperature=21.5' |
  socat - UNIX-SENDTO:/run/tiny-edge/tiny-edge.sock
```

The agent answers only senders bound to an abstract address, as
`tiny-edge publish` is; others get no answer.

The socket is mode 0660 with the group `local.group`, in a 0750 directory.
Add a program's user to that group (`addgroup tiny-edge`, then
`adduser app tiny-edge`) to let it send. Without the group, only the
agent's user can send. A sender can only send telemetry.

## Restart

| `restart.command` | What a restart does |
|---|---|
| Not set (the binary's default) | The agent starts itself again (`execv()`); the device does not reboot |
| Set, for example `/sbin/reboot` (the packaged configuration) | The agent runs it and waits up to `restart.timeout` seconds for the system to stop it. If the command fails, or the system does not stop the agent in time, the agent starts itself again. The command itself is stopped after 60 s |

After the reboot or the new start, the operation is reported as
successful. A binary run by hand or in a container never reboots its host,
since the default has no command.

## Firmware update

The agent updates the device's image through commands you configure, and
keeps the model the client has on every port: a new image boots on trial,
and stays only once it reaches Cumulocity and confirms itself. An image
that does not confirm within 15 minutes (`TEDGE_FIRMWARE_CONFIRM_TIMEOUT_S`)
is rolled back.

1. The agent downloads the image to `firmware.image_dir`.
2. It runs `firmware.install_command` with the image's path as `$1`. If the
   command fails or times out, the operation fails and nothing restarts.
   The operation's failure text is the last line the command printed
   (`install failed: signature verification failed`). All of its output is
   in the agent's log, which Cumulocity can fetch as the `tedge-log` log
   type.
3. It runs `firmware.reboot_command` (by default `restart.command`).
4. The new image starts the agent. Once it connects, the agent runs
   `firmware.commit_command`, and the operation succeeds.
5. If it does not connect and confirm in time, the agent restarts the
   device, and the bootloader or `firmware.rollback_command` restores the
   old image. The old image reports the operation failed, rolled back.

The firmware state is a small file in `<state_dir>/firmware/`. With it the
agent tells a reboot from its own restart, and asks again for a reboot
that did not happen (3 times at most).

The steps are either separate commands (RAUC, SWUpdate, and the others
below), or one handler script, which can also refuse an update before the
download and check the new image's health.

### A handler script

`firmware.handler` names one program that the agent runs for every step,
with the step's name as `$1`:

```sh
#!/bin/sh
set -eu
case $1 in
check)    [ ! -e /run/my-app/busy ] || { echo "the machine is running" >&2; exit 1; } ;;
install)  rauc install "$TINY_EDGE_IMAGE" ;;
verify)   wget -q -T 5 -O /dev/null http://127.0.0.1:8080/health ;;
commit)   rauc status mark-good ;;
rollback) rauc status mark-bad ;;
esac
```

```
firmware.handler = /usr/lib/tiny-edge/firmware-rauc
firmware.version_command = . /etc/os-release && echo "$VERSION_ID"
restart.command = /sbin/reboot
agent.state_dir = /data/tiny-edge
```

| Step | Runs | When it fails | Limit |
|---|---|---|---|
| `check` | In the old image, before the download | The operation fails; nothing is downloaded | 60 s |
| `install` | In the old image, after the download | The operation fails; nothing restarts | `firmware.install_timeout` |
| `verify` | In the new image, once it has reached Cumulocity | Tried again every 10 s. At the limit, the operation fails and the image is rolled back at once | `firmware.verify_timeout` |
| `commit` | In the new image, after `verify` | The image stays on trial until the 15 minutes are up | 20 s |
| `rollback` | In the new image, after it was refused or used up its trial boots | Tried once more at the next start | 300 s |

The rules for a handler:

- Exit 0 goes on, and any other status fails the step. The last line it
  printed, on either output, is the reason Cumulocity shows, cut to about
  110 bytes: `check failed: the machine is running`.
- Exit 0 for a step it does not know. A later version may add steps, and a
  `case` without a default does this by itself. This also means that a
  misspelled step passes: test each one.
- Do not reboot in it: the agent does that, with
  `firmware.reboot_command`.
- A step can run more than once (power lost, a second try), so it must be
  safe to repeat.
- One update crosses two images: the old image's handler runs `check` and
  `install`, and the new image's runs the rest. Ship it in every image, at
  the same path.
- It must be executable, belong to root or the agent's user, and not be
  writable by others. The agent does not run it otherwise, and `--check`
  warns.

It finds in its environment:

| Variable | Value | Steps |
|---|---|---|
| `TINY_EDGE_OLD_VERSION` | The version the update goes from | All |
| `TINY_EDGE_NEW_VERSION` | The version the update goes to | All |
| `TINY_EDGE_IMAGE` | The downloaded image's path, or its address with `firmware.download = proxy` | `install` |
| `TINY_EDGE_FIRMWARE_NAME` | The firmware's name in Cumulocity | `check`, `install` |
| `TINY_EDGE_HANDLER_API` | `1`. It changes only when existing handlers have to | All |

The separate commands get the same variables. The time limit, the reboot,
and the rollback of an image that does not reach Cumulocity stay with the
agent: a handler cannot turn them off. While `verify` runs, the agent
refuses a restart and another firmware update.

To try a step by hand:

```sh
TINY_EDGE_OLD_VERSION=1.0 TINY_EDGE_NEW_VERSION=1.1 /usr/lib/tiny-edge/firmware-rauc check; echo $?
```

### The handlers that come with it

`cmake --install` puts these into `/usr/lib/tiny-edge/`; the sources are in
[examples/firmware/handler/](examples/firmware/handler/). They need no
editing, and the head of each one lists its settings.

| Handler | Installer | Reboot | An image that fails |
|---|---|---|---|
| `firmware-rauc` | RAUC, `.raucb` bundles | Yes | The bootloader takes the old slot |
| `firmware-mender` | Mender's client in standalone mode, `.mender` Artifacts | Yes | `mender-update rollback` |
| `firmware-openwrt` | `sysupgrade` | It flashes in place of the reboot | **Stays**: OpenWrt has one image |
| `firmware-http` | An updater of yours, with an HTTP interface on the device | As you set | The updater's `/rollback` |
| `firmware-app-dir` | `tiny-edge-ab`, an application directory | None | `tiny-edge-ab rollback` |

- **Your own checks.** The RAUC, Mender, and OpenWrt handlers run
  `/etc/tiny-edge/hooks/firmware-check` and
  `/etc/tiny-edge/hooks/firmware-verify` in those steps, when they exist and
  are executable. Exit 0 passes; the last line printed is the reason.
- **OpenWrt.** Add `/etc/tiny-edge/` to `/etc/sysupgrade.conf`: the flash
  would otherwise remove the device's key and certificate, and the `check`
  step refuses the update without it. With nothing to roll back to, a
  failing `firmware-verify` is only logged, and an image that does not
  reach Cumulocity restarts every 15 minutes until it does.
- **Mender.** Turn off its own service: tiny-edge starts the updates.
- **HTTP.** Each step is a `POST` to `http://127.0.0.1:8088/firmware/<step>`,
  and the body of `install` is the image (or, with
  `firmware.download = proxy`, its address is in `X-Firmware-Url`). A 2xx answer passes, and the
  response's last line is the reason of a failure. It needs `curl`; the
  head of the script has the details.

### Who downloads the image

Cumulocity gives out an image only to a request with the device's token,
which most installers cannot send, and which should not leave the agent.
There are two ways, set with `firmware.download`:

| | `file` (default) | `proxy` |
|---|---|---|
| The installer gets | The path of the downloaded image | An address, `http://127.0.0.1:<port>/<random>/image` |
| Room needed | One image, in `firmware.image_dir` | None |
| The network must work | During the download | During the whole install |
| RAUC | Yes | Yes: bundles in the `verity` or `crypt` format, and a kernel with NBD |
| Mender | Yes | Yes |
| SWUpdate | `swupdate -i "$1"` | `swupdate -d "-u $1"` |
| `sysupgrade`, `tiny-edge-ab` | Yes | No: they need the whole file |

With `file`, on a device with little flash, point `firmware.image_dir` at a
tmpfs (`/tmp`) when there is enough memory.

With `proxy`, the agent serves the address while the install step runs, and
fetches from Cumulocity what the installer asks for:

- **Partial downloads.** `Range` (`0-99`, `100-`, `-100`), `If-Range`,
  `HEAD`, `ETag`, and `Last-Modified` are passed on, and nothing is stored.
  Cumulocity serves one range in a request; an installer that asks for
  several at once gets the whole image, as HTTP allows.
- **Broken connections.** A transfer that breaks between Cumulocity and the
  device is continued where it stopped, without the installer noticing.
  After 5 tries without progress, it ends, and the operation fails with the
  cause.
- **Several connections** are accepted and served one after the other, over
  one connection to Cumulocity.
- `firmware.install_timeout` (30 minutes) now covers the download too: raise
  it on a slow link.
- **Who can read it.** Only programs on the device, and only with the
  address, which is new for each update. An installer usually has it on its
  command line, where other users of the device can see it: they can then
  read the image while the update runs, but never the token.

### RAUC

With boot counting in the bootloader, RAUC falls back to the old slot by
itself:

```
firmware.install_command = rauc install "$1"
firmware.commit_command = rauc status mark-good
firmware.version_command = . /etc/os-release && echo "$VERSION_ID"
restart.command = /sbin/reboot
agent.state_dir = /data/tiny-edge
```

Turn off any service that marks the slot good at every boot
(`rauc-mark-good.service`): the commit command must decide. Each
unconfirmed boot lasts up to 15 minutes, so with 3 boot attempts the old
slot is back after 45 minutes in the worst case.

**The bootloader must count only unconfirmed boots.** RAUC's example script
for U-Boot counts every boot and relies on that service to reset the count:
without it, a healthy device changes to its old slot after 3 ordinary
reboots. Set `boot-attempts=9` and `boot-attempts-primary=3` in RAUC's
`system.conf`, and let the script lower the count only when it is 3 or less.
[tiny-edge-ab.env](yocto/meta-tiny-edge-luckfox/recipes-bsp/u-boot/files/tiny-edge-ab.env)
does.

### SWUpdate

With U-Boot's `bootcount` and `upgrade_available`:

```
firmware.install_command = swupdate -i "$1"
firmware.commit_command = fw_setenv upgrade_available 0
restart.command = /sbin/reboot
agent.state_dir = /data/tiny-edge
```

### A script

On a single root file system, a script does the work:

```
firmware.install_command = /usr/lib/my-update install "$1"
firmware.commit_command = /usr/lib/my-update commit
firmware.rollback_command = /usr/lib/my-update rollback
restart.command = /sbin/reboot
```

An installer that takes effect without a reboot (it swaps files and
restarts services) sets `firmware.reboot_command = none`. The agent then
only starts itself again, and counts each start on trial: after
`firmware.trial_boots` (3) unconfirmed starts, it runs the rollback
command.

### Rugix Ctrl

Rugix boots the spare boot group only once, so the reboot that starts a
trial and the reboot that ends one differ.
[`tiny-edge-rugix-reboot`](examples/firmware/rugix/tiny-edge-rugix-reboot)
picks between them: the spare group when the default group runs, the
default group (the old image) otherwise.

```
firmware.install_command = rugix-ctrl update install --reboot no "$1"
firmware.reboot_command = /usr/bin/tiny-edge-rugix-reboot
firmware.commit_command = rugix-ctrl system commit
restart.command = rugix-ctrl system reboot
```

### An application directory

On a device whose root file system is not updated (or in a container),
[`tiny-edge-ab`](examples/firmware/ab-dir/tiny-edge-ab) installs an
application into one of two directories and switches between them, with no
reboot. Its image is a gzip'd tar with a `VERSION` file, built by
`make-image.sh`; it refuses names outside the slot.

```
firmware.install_command = tiny-edge-ab install "$1"
firmware.commit_command = tiny-edge-ab commit
firmware.rollback_command = tiny-edge-ab rollback
firmware.version_command = tiny-edge-ab version
firmware.reboot_command = none
```

Each installer's full configuration is in
[examples/firmware/](examples/README.md#firmware-update-on-a-device).

### Rules

- `agent.state_dir` must be on storage that both slots mount (a data
  partition). Otherwise the firmware state is lost in the switch.
- The version must change with the image: `VERSION_ID` in the image's
  `/etc/os-release`, or a `firmware.version_command` that reads it. A fixed
  `firmware.version` makes every update look rolled back. `--check` warns
  about it.
- Either the bootloader rolls back, or `firmware.rollback_command` or the
  handler's `rollback` step does. With none of them, an image that cannot
  connect is never rolled back: the agent restarts the device every 15
  minutes until the image connects.
- The install command must not reboot the system itself: the agent
  reboots once the command has ended. A reboot during the command makes
  the next start report the operation failed.
- If the agent is stopped during the install, it stops the install
  command, and with a reboot command its next start in the same boot
  reboots the device, since
  only a reboot shows whether the installer had switched the bootloader
  (an installer daemon such as RAUC may finish on its own). After the
  reboot, a new image is on trial and confirmed or rolled back as usual,
  and the operation is reported as failed, since the agent stopped while
  it ran.
- tiny-edge does not check the image's signature. The installer must: RAUC
  bundles and SWUpdate images are signed.
- `firmware.image_dir` needs room for one image, unless
  `firmware.download = proxy`. A full disk fails the
  operation with a clear reason.
- An install command or a handler with no way to reboot (no `restart.command`, no
  `firmware.reboot_command`) is a configuration error.
- Without a handler or `firmware.install_command`, Cumulocity still offers
  firmware update for the device, and each request fails before the
  download.
  The agent warns at start.

## Shell command and remote access

`c8y_Command` runs a command with `/bin/sh` when `shell.allow` names its
prefix:

```
shell.allow = uptime, df -h, free, systemctl status tiny-edge
```

Without `shell.allow`, every command is refused with the reason. A command
with `;`, `|`, `&`, `$`, `>`, `<`, or a backquote is always refused. An
entry is a prefix: `df` also allows `dfx`. End an entry with a space, or
write the whole command. A command stops after 30 s, with its process
group.

Remote access tunnels reach the device and its local network, as the
build's policy allows (`lan`). `remote_access.allow` narrows it to a list,
for example `127.0.0.1:22`, or `none` to refuse every tunnel. The client
connects over IPv4 only, without a proxy.

## Security

| | |
|---|---|
| User | root by default. Restart, firmware update, and most shell commands need it |
| Configuration file | 0600, owned by root: it may hold a one-time password. The agent warns when others can read a file with a secret |
| State directory | 0700; the device key 0600 |
| One-time password | Never logged, wiped from the command line, never passed to a restart. The registration URL holds one, so it goes to `<state_dir>/registration-url` (0600), and also to the terminal when the agent is run by hand |
| Local socket | 0660 with `local.group`. A sender can only send telemetry. `local.socket` may not be in `agent.state_dir` |
| Commands | Only those in the root-owned configuration, run with `$1` for the agent's own arguments. Nothing from the cloud is put into them |
| Shell command | Closed until `shell.allow` names a prefix |
| Firmware image | 0600 in a 0700 directory, deleted after the install. Its signature is the installer's job |

To run the agent as its own user, when it uses no restart command,
firmware update, or shell command:

```sh
adduser -S -D -H tiny-edge    # BusyBox; useradd --system tiny-edge elsewhere
chown tiny-edge /etc/tiny-edge/tiny-edge.conf
systemctl edit tiny-edge
```

```ini
[Service]
User=tiny-edge
Group=tiny-edge
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
NoNewPrivileges=yes
```

## What it does not do

Compared with thin-edge.io:

| thin-edge.io | tiny-edge on Linux |
|---|---|
| Software management (apt, apk, opkg) | No |
| A local MQTT broker and the thin-edge.io MQTT API | No: the local socket, for telemetry only |
| Child devices, services, the entity store | No |
| Plugins, custom operations, workflows | No |
| Configuration management of any file | No: only the client's own types (`trusted-roots`) |
| Log upload through plugins | Files, and a command's output |
| The `tedge` CLI | `tiny-edge --check` and the configuration file |
| Clouds other than Cumulocity | No |
| Firmware update | Yes, through commands |
| Restart, shell command, remote access, log upload, telemetry, parameters, certificate renewal | Yes |

## Not in this port yet

| | Why |
|---|---|
| Tested on a device against a tenant | Onboarding, vitals, log upload, restart, a shell command, a tunnel, and firmware updates are still to be run on a real device |
| IPv6, an HTTP proxy | The client has neither |
| A rate limit on the local socket | A sender in `local.group` can fill the telemetry buffer, which drops the oldest measurements |
| Streaming the image to the installer | The image is written to a file first, so the device needs room for one image |

## How the port maps the interface

The POSIX port's, with one addition:

| Interface | Linux port |
|---|---|
| `firmware.h` | The image as a file in `firmware.image_dir`; the install, commit, rollback, and reboot commands; the trial state in `<state_dir>/firmware/state`, written atomically ([src/tedge_port_fw.c](src/tedge_port_fw.c), [src/tedge_fw_state.c](src/tedge_fw_state.c)) |

An application other than the agent can use the library and the firmware
backend: link `tedge::tedge` and see [include/tedge/linux.h](include/tedge/linux.h).
