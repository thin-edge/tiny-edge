No task adds Linux code to `core/` or changes `provisioning/` or
`include/tedge/port/`. The two portable core bug fixes the port found are
tasks of their own (3.12, 3.13). POSIX port changes are tasks of their own
(1.2 to 1.4), apart from the Linux port's.

## 1. Port and agent

- [x] 1.1 Add `ports/linux/` with `CMakeLists.txt` (Linux only), `cmake/defaults.cmake`, and the agent; add `"linux": {"posix"}` to `BUILDS_ON` in `scripts/check-portability.py`; build in `debian:bookworm` and `alpine` with Docker
- [x] 1.2 POSIX port: `TEDGE_POSIX_FIRMWARE_BACKEND`, `TEDGE_POSIX_EXTRA_SOURCES`, and `TEDGE_POSIX_EXTRA_INCLUDE_DIRS` in `CMakeLists.txt` and `options.cmake` (the firmware options with the NuttX port's defaults; the build still stops without the backend); the `/dev/urandom` fallback; POSIX tests on Linux and macOS
- [x] 1.3 POSIX port: the `shell_allow_list` and `run_command` fields, used by `tedge_shell_cmd.c` for the check, the help text, and running; a POSIX test with them set, empty, and unset
- [x] 1.4 POSIX port: the `log_line` and `log_level` fields and `tedge_posix_log()` in `tedge_port_log.c`, the log ring fed as before; a POSIX test with them set and unset
- [x] 1.5 Agent configuration parser (`agent/config.c`): the file format, every key in the design's table, flags with `getopt_long()`, `TINY_EDGE_OTP`, validation, exit status 78; `tests/test_config.c`
- [x] 1.6 Agent start-up and stop: identity (os-release, device-tree or DMI model, the kept device ID), `tedge_posix_configure()`, `tedge_init()`, `tedge_start()`, signals through a self-pipe, `tedge_stop()` on `SIGTERM` and `SIGINT`, the restart command line without the one-time password, `--version`, `--check`; `tests/test_identity.c`
- [x] 1.7 One-time password applied once (SHA-256 in `<state_dir>/otp-applied`), the registration URL written to `<state_dir>/registration-url`, and the warning for a configuration file with a secret that others can read
- [x] 1.8 Syslog output (`agent.log = syslog`, `--syslog`) through `log_line`
- [x] 1.9 Vitals (`agent/vitals.c`): `device` and `disk` measurements from `/proc`, `/sys`, and `statvfs()`, the unit in each name; `tests/test_vitals.c` with fixtures and a check that both measurements fit the core's buffer
- [x] 1.10 Log tail reader (`agent/logs.c`) and `log.<type>` registration: backwards scan, `searchText`, `maximumLines`, the snapshot for the second pass, rotation, regular files only with `O_NOFOLLOW`, logs from a command; `tests/test_log_tail.c`
- [x] 1.11 Local line parser (`agent/line.c`): the four line kinds, `@<time>`, every limit; `tests/test_line.c`
- [x] 1.12 Local socket (`agent/local.c`): bind, directory and socket modes and group, the answers, several lines per datagram, socket removed on stop
- [x] 1.13 `tiny-edge publish` (`agent/publish.c`): autobind, send, wait 2 s, exit status 0, 1, or 2, and `publish -` for standard input; `tests/test_smoke.sh` starts the daemon against `example.invalid` and publishes
- [x] 1.14 Command runner (`src/tedge_linux_cmd.c`): `/bin/sh -c` with `$1`, standard input from `/dev/null`, a clean signal state, no inherited descriptors, output into the log or a file, a timeout that stops the process group; `tests/test_fw_cmd.c` with shell scripts
- [ ] 1.15 Restart: `restart_request` checks the command, the restart function runs it and waits `restart.timeout`, then falls back to `execv()` (done); check in Docker that `SIGTERM` during the wait leaves the core's restart marker, so the operation is reported after the start (open: the operation needs a connected client, so this check moves to 1.20)
- [x] 1.16 Firmware state machine (`src/tedge_fw_state.c`, pure): `installing`, `trial`, and `rolledback` with `R`, the count, the attempts, and the boot ID, the start-up decision, `trial_boots`; `tests/test_fw_state.c` with every row of the design's tables
- [x] 1.17 Firmware backend (`src/tedge_port_fw.c`, `include/tedge/linux.h`): `firmware.h` on the image file and the state file, `tedge_linux_fw_start()` returning "run" or "reboot", the version rules, `-ENOTSUP` without an install command, `firmware.reboot_command`
- [x] 1.18 Firmware end to end in Docker without a tenant: `tests/test_fw_e2e.c` drives `firmware.h` the way the core does, with script installers that succeed, fail, time out, and are interrupted, a commit that fails, and a rollback command; restarts simulated by configuring the backend again
- [x] 1.19 Shell command and remote access from the configuration: `shell.allow` into `shell_allow_list`, the `remote_access_allow` hook for `remote_access.allow` and `none`; tests for the hook's decisions (`config_remote_access_allowed()` in `test_config`)
- [ ] 1.20 On a Linux device or VM with a test tenant (the maintainer's, not CI): onboard, vitals, log upload, restart with `/sbin/reboot`, a shell command, a tunnel to `127.0.0.1:22`
- [ ] 1.21 On the same device: firmware update with a script installer that succeeds, one whose install fails, and one whose image cannot connect (rolled back); record the results in the README
- [x] 1.22 Confirm that `git diff HEAD -- core/ provisioning/ include/` holds only the two core fixes (3.12, 3.13)

## 2. Build, packaging, CI, docs

- [x] 2.1 `cmake/size.cmake`: `MinSizeRel` default, sections and `--gc-sections` for the agent, the library, and the fetched mbedTLS, `TEDGE_LINUX_LTO`, `TEDGE_LINUX_STRIP`, `TEDGE_LINUX_STATIC` with the glibc warning
- [x] 2.2 Measure a static musl build with LTO on and off, and with each feature off; record the sizes in the README (measured on aarch64 with `build-static.sh`, the release build; LTO saves 1%, so it stays off)
- [ ] 2.3 Try a smaller mbedTLS configuration; adopt it (with a generic POSIX option for an mbedTLS user configuration file, as its own task) only if it saves at least 15% and the TLS tests pass; record the result either way (not tried yet)
- [x] 2.4 `cmake/zig.cmake` and `scripts/build-static.sh`: x86_64, aarch64, armv7, then armv6 and mipsel; run each in Docker (`linux/amd64`, `linux/arm64`, `linux/arm/v7`, `linux/arm/v6`, `linux/mipsle`) with `--version`, `--check`, and the smoke test; drop a target that fails and record why (done: `mipsel` first trapped on an unaligned access in the core's telemetry ring; with that fixed (3.13) it passes and is a default target)
- [x] 2.5 `size-budget.txt` with the measured sizes plus 10%, and `scripts/size-check.sh`
- [ ] 2.6 Measure `VmRSS` and `VmHWM` after 20 s on each target, and check `TEDGE_HEAP_SIZE` against the client's peak; record both in the README (aarch64 measured and recorded, before a connection; the other targets run under QEMU here, whose numbers are the emulator's, and the heap peak needs a connected client: both move to the device tests, 1.20)
- [x] 2.7 `packaging/tiny-edge.conf` (every key, with the design's set values), `packaging/tiny-edge.service`, and `packaging/tiny-edge.init`; `cmake --install` rules that keep an existing configuration
- [x] 2.8 Check the unit in a systemd container (start, `SIGTERM`, restart after a crash, no restart after status 78) and the init script in an `alpine` or BusyBox container (start, stop, status, logs to syslog)
- [x] 2.9 `.github/workflows/linux.yml`: native GCC and Clang with `-DTEDGE_WERROR=ON` and the reduced build, `alpine`, the static matrix with zig pinned, the size check and job summary, the QEMU smoke tests, artifacts
- [x] 2.10 `.github/workflows/posix.yml`: runs with the new POSIX options set (a step that checks `TEDGE_FIRMWARE_UPDATE` without a backend still stops; the runtime fields are covered by the POSIX tests)
- [x] 2.11 `release-please.yml`: a job like the `tedge-onboard` one that builds the static targets and attaches `tiny-edge-<version>-<target>.tar.gz` and `tiny-edge-<version>-SHA256SUMS`
- [x] 2.12 `ports/linux/README.md` in the style of `ports/posix/README.md`: build, cross build, install, the configuration table, the local line format, restart, firmware update with RAUC, SWUpdate, and a script (and the state directory, version, mark-good, and signature rules), security and running as a service user, sizes per target, what it does not do compared with thin-edge.io, not in this port yet
- [x] 2.13 Top-level README: Linux in the port table, the concern table, and the repository layout; `ports/posix/README.md` points Linux devices to the new port and lists the new POSIX options
- [x] 2.14 Run `scripts/check-portability.py` and every workflow locally where it can run (Docker), then check the change against `openspec/config.yaml`'s rules (the native job's steps in `ubuntu:24.04` with GCC and Clang, the Alpine job, the static builds with zig on macOS and their binaries in Docker; `actionlint` on the workflows)
- [x] 2.15 POSIX port: `tedge_port_random32()` checks the result of the random source (through `tedge_port_random()`), so an optimized build with `_FORTIFY_SOURCE` and `-DTEDGE_WERROR=ON` passes on Ubuntu; POSIX tests on macOS

## 3. Review fixes

- [x] 3.1 Restart wait: `restart()` waits on the signal pipe, so `SIGTERM` during the wait ends the agent with status 0 at once, from the firmware start-up check (main thread) as from `c8y_Restart` (client thread); the client thread no longer closes the local socket; smoke test case
- [x] 3.2 `SIGTERM` during the wait for a network interface stops the agent with status 0 at once; smoke test case with `device.interface = nonexistent0`
- [x] 3.3 Commands' exit statuses: `SIGCHLD` reset to the default at start, `SIGPIPE` ignored; `tedge_linux_run()` returns `-ECHILD` when a status is lost instead of 0; smoke test case with `SIGCHLD` ignored by the parent
- [x] 3.4 Stop during an install: `tedge_linux_stop_commands()` stops every running command's process group on the agent's exit; the backend keeps the `installing` state and the core's marker; at the next start in the same boot, `installing` with `R == V` reboots (with a reboot command) instead of clearing; `test_fw_state` cases
- [x] 3.5 Firmware state durability: `fsync()` of the firmware directory after the state file's rename and unlink
- [x] 3.6 A failed write of the `trial` state after a successful install no longer fails the update
- [x] 3.7 A mutex around the firmware backend's state, shared by the download, client, and delayed-work threads
- [x] 3.8 `local.socket` inside `agent.state_dir` and a relative `vitals.disk` are configuration errors (78); `test_config` cases
- [x] 3.9 `tedge_linux_run()` with `out_len == 0` drops the output instead of writing past it
- [x] 3.10 The one-time password is not applied when its hash cannot be computed, instead of at every start
- [x] 3.11 CLI: `publish -h`/`--help` exits 0; `--check` prints the log level's name and the effective device type; `-h`/`--help` in the usage
- [x] 3.12 Core: the `log_level` parameter's default as a string literal, so Clang 14 builds the core; CI job in `debian:bookworm` with Clang 14 for the Linux and POSIX ports
- [x] 3.13 Core: the telemetry ring's record header read and written with `memcpy()` (no unaligned access); `mipsel` back in `build-static.sh`'s defaults, CI (through `qemu-mipsel`), the release, and the size budget
- [x] 3.14 `tests/test_features.c`: the client's configuration, from which the supported operations are built, follows the feature options, on and off
- [x] 3.15 Smoke test as root: a member of `local.group` may send, another user may not; socket and directory modes and group
- [x] 3.16 README, spec, and design: generic firmware failure reasons, a log path that is not a regular file is not offered, the local socket's partial send when the buffer fills, line limits, the 15-minute reboot loop without a rollback path, the install command must not reboot, flag and range gaps, the armv7 example, the systemd restart rule
- [ ] 3.17 A script under `ports/linux/tests/` that repeats the systemd and BusyBox container checks of 2.8 (not in ctest)

## 4. Examples

- [x] 4.1 `examples/firmware/ab-dir/`: `tiny-edge-ab`, an A/B installer for an application directory with no reboot (install, commit, rollback, version, status; refuses images without `VERSION`, with absolute names or `..`, or whose activate hook fails), `make-image.sh`, and its configuration; `tests/test_ab_update.sh` in ctest
- [x] 4.2 `examples/firmware/{rauc,swupdate,rugix}/`: a `tiny-edge.conf` for each installer; `tiny-edge-rugix-reboot` boots the spare group to start a trial and the default group to end one
- [x] 4.3 `examples/docker/`: an Alpine image with a static `tiny-edge` and `tiny-edge-ab`, and `run.sh` to start it against a tenant and print the registration URL; a `docker-example` job in `linux.yml`
- [x] 4.4 `examples/README.md`: trying the agent in Docker, a firmware update from the tenant's firmware repository, and a comparison of the installers; links from `ports/linux/README.md`

## 5. Follow-ups from review

- [x] 5.1 Device type `tiny-edge-linux` (was `thin-edge.io-linux`), so the agent is not read as thin-edge.io
- [x] 5.2 A macOS development build: CMake accepts Darwin (no static linking; `-dead_strip`); sockets without `SOCK_CLOEXEC`; the device ID from `getifaddrs()`; load and uptime from the kernel; `tiny-edge publish` answers through a path socket in a private directory, which the agent answers only off Linux; the `/proc` test case and `stat -c` in the tests made portable; a `macos` job in `linux.yml`; "On macOS" in the README
- [x] 5.3 Big-endian `mips` (ath79 routers) in `build-static.sh`'s defaults, the size budget, the README, and CI; CI runs `--version` and `--check` only, since `getifaddrs()` hangs under qemu-user for a big-endian guest on a little-endian host (a bare `getifaddrs()` program hangs the same way)
- [x] 5.4 `tests/openwrt/run.sh`: the smoke test for `mips` on OpenWrt 24.10.8 (Malta, big-endian) in `qemu-system-mips`, with the binary and the test added to the initramfs; in CI's `mips` job and runnable on macOS or Linux. `test_smoke.sh` reads modes with `ls -ld` where there is no `stat`, and sleeps whole seconds where `sleep` takes only integers (OpenWrt's BusyBox)
- [x] 5.5 `mipsel` on OpenWrt too: `tests/openwrt/run.sh` picks the little- or big-endian Malta image from the binary's ELF header; CI runs it for both MIPS targets

## 6. The firmware handler

- [x] 6.1 Core: the optional hooks `firmware_request` and `firmware_reason`, and `-EAGAIN` from `firmware_confirm_check`; another update is refused while the test boot is undecided
- [x] 6.2 `firmware.handler` and `firmware.verify_timeout`: one script for check, install, verify, commit, and rollback, with the reason of a failure in the operation; an image that fails `verify` is rolled back at once
- [x] 6.3 `tests/test_fw_handler.c` (the core's flow with a real script), `tests/test_fw_examples.sh`, and `examples/firmware/handler/` for RAUC and an application directory
- [x] 6.4 Handlers for Mender, OpenWrt, and an updater with an HTTP interface, beside RAUC's; all installed as `lib/tiny-edge/firmware-<installer>`, with the optional hooks `firmware-check` and `firmware-verify`; `tests/openwrt/run.sh` runs the OpenWrt one's `check` and a refused `install` with the real `sysupgrade`
- [x] 6.5 `firmware.download = proxy`: the installer reads the image from a one-time loopback address, with ranges, conditional ranges, HEAD, and continuation of broken transfers; the core's `firmware_source` hook and `keep_alive`; `tests/test_fw_proxy.py` against a server that breaks, redirects, and refuses
- [x] 6.6 Ranges of a binary on a tenant: any single one is served, several at once get a 422, for which the proxy falls back to the whole image
- [ ] 6.7 A firmware update with a handler against a tenant, and with RAUC, Mender, and OpenWrt on a device
