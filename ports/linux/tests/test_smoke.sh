#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The daemon as a service manager runs it, without a tenant: the
# configuration check, a start against example.invalid, telemetry through
# tiny-edge publish, and a clean stop on SIGTERM.
#
#   test_smoke.sh <tiny-edge binary>
set -u
bin=$1
t=$(mktemp -d /tmp/tedge-smoke-XXXXXX)
pid=
fail=0
users=
cleanup() {
	if [ -n "$pid" ]; then kill -9 "$pid" 2>/dev/null; fi
	for u in $users; do
		if command -v userdel >/dev/null; then userdel "$u"; else deluser "$u"; fi
	done 2>/dev/null
	if [ -n "$users" ]; then
		if command -v groupdel >/dev/null; then groupdel te-smoke; else delgroup te-smoke; fi 2>/dev/null
	fi
	rm -rf "$t"
}
trap cleanup EXIT

# Waits up to $2 tenths of a second for process $1 to end; sets $status
# and $waited.
wait_end() {
	waited=0
	while kill -0 "$1" 2>/dev/null && [ $waited -lt "$2" ]; do
		nap
		waited=$((waited + 1))
	done
	if kill -0 "$1" 2>/dev/null; then
		kill -9 "$1" 2>/dev/null
	fi
	wait "$1"
	status=$?
}

# A file's permission bits in octal: GNU and BusyBox stat, BSD stat
# (macOS), or ls -ld where there is no stat (OpenWrt's BusyBox).
perm() {
	if command -v stat >/dev/null; then
		stat -c %a "$1" 2>/dev/null || stat -f %Lp "$1"
		return
	fi
	# shellcheck disable=SC2012 # one named file, mode string only
	ls -ld "$1" | awk '{
		m = substr($1, 2, 9); o = ""
		for (i = 0; i < 3; i++) {
			d = 0
			if (substr(m, i * 3 + 1, 1) == "r") d += 4
			if (substr(m, i * 3 + 2, 1) == "w") d += 2
			if (substr(m, i * 3 + 3, 1) ~ /[xs]/) d += 1
			o = o d
		}
		sub(/^0+/, "", o); print o
	}'
}

# A tenth of a second, or a whole one where sleep takes only integers
# (OpenWrt's BusyBox); the waits below then last longer, not shorter.
if sleep 0.1 2>/dev/null; then
	nap() { sleep 0.1; }
else
	nap() { sleep 1; }
fi

check() {
	if ! eval "$1"; then
		echo "FAIL: $2" >&2
		fail=1
	fi
}

cat >"$t/tiny-edge.conf" <<CONF
# smoke test
c8y.url = example.invalid
device.id = smoke-test
agent.state_dir = $t/state
agent.log_level = info
local.socket = $t/run/tiny-edge/tiny-edge.sock
local.group = no-such-group-here
vitals.interval = 10
log.app = $t/app.log
log.cmd = !echo from a command
shell.allow = uptime, df -h
restart.command = /bin/true
CONF
chmod 600 "$t/tiny-edge.conf"
mkdir "$t/run" # as /run is
echo "a log line" >"$t/app.log"

check '"$bin" --version | grep -q "^tiny-edge "' "--version"
check '"$bin" --check -c "$t/tiny-edge.conf" >"$t/check.out" 2>&1' "--check"
check 'grep -q "^device.id = smoke-test$" "$t/check.out"' "--check shows the id"
check 'grep -q "^c8y.url = example.invalid$" "$t/check.out"' "--check shows the tenant"
# A flag wins over the file.
check '"$bin" --check -c "$t/tiny-edge.conf" -t b.example.com 2>/dev/null | grep -q "^c8y.url = b.example.com$"' "-t overrides"
# --check shows values the configuration takes, and the effective type.
check 'grep -q "^agent.log_level = info$" "$t/check.out"' "--check shows the level's name"
check '"$bin" --check -c "$t/tiny-edge.conf" -l debug 2>/dev/null | grep -q "^agent.log_level = debug$"' "-l overrides the level"
check 'grep -q "^device.type = .*(the build.s default)$" "$t/check.out"' "--check shows the default type"
check '"$bin" --help >/dev/null 2>&1' "--help exits 0"
check '"$bin" publish --help | grep -q "^usage: tiny-edge publish"' "publish --help exits 0"
"$bin" publish --bogus >/dev/null 2>&1
check '[ $? -eq 2 ]' "publish with a bad flag exits 2"

# A malformed line: status 78 and the line named.
printf 'c8y.url = a\nno equals sign\n' >"$t/bad.conf"
"$bin" -c "$t/bad.conf" 2>"$t/bad.err"
check '[ $? -eq 78 ]' "malformed configuration exits 78"
check 'grep -q "bad.conf:2" "$t/bad.err"' "the bad line is named"
# A named file that is missing: 78 too.
"$bin" -c "$t/missing.conf" 2>/dev/null
check '[ $? -eq 78 ]' "a missing -c file exits 78"

"$bin" -c "$t/tiny-edge.conf" 2>"$t/daemon.log" &
pid=$!
sock=$t/run/tiny-edge/tiny-edge.sock
i=0
while [ ! -S "$sock" ] && [ $i -lt 100 ]; do
	nap
	i=$((i + 1))
done
check '[ -S "$sock" ]' "the socket appears"
check '[ "$(perm "$sock")" = 600 ]' "the socket is 0600 without the group"

"$bin" publish -s "$sock" measurement env temperature=21.5 humidity=40
check '[ $? -eq 0 ]' "a measurement is accepted"
"$bin" publish -s "$sock" measurement env temperature=hot 2>"$t/pub.err"
check '[ $? -eq 1 ]' "a malformed line is refused"
check 'grep -q "error 1:" "$t/pub.err"' "the refusal names the line"
printf 'event door_open Door opened\n# a comment\nalarm major disk_full Full\nclear disk_full\n' |
	"$bin" publish -s "$sock" -
check '[ $? -eq 0 ]' "lines from standard input"
TINY_EDGE_SOCKET=$sock "$bin" publish clear something
check '[ $? -eq 0 ]' "the socket from the environment"
"$bin" publish -s "$t/none.sock" clear x 2>/dev/null
check '[ $? -eq 2 ]' "no agent: status 2"

# The process's own view.
check 'kill -0 "$pid"' "the daemon runs"
if [ -r "/proc/$pid/status" ]; then
	grep -E '^(VmRSS|VmHWM)' "/proc/$pid/status" | tr '\n' ' '
	echo
fi
check '[ "$(perm "$t/state")" = 700 ]' "the state directory is 0700"
check '[ "$(cat "$t/state/device-id" 2>/dev/null)" = "" ]' "a configured id is not kept"

kill -TERM "$pid"
i=0
while kill -0 "$pid" 2>/dev/null && [ $i -lt 150 ]; do
	nap
	i=$((i + 1))
done
wait "$pid"
status=$?
pid=
check '[ $status -eq 0 ]' "SIGTERM: exit status 0 (got $status)"
check '[ $i -lt 150 ]' "SIGTERM: stopped within 15 s"
check '[ ! -e "$sock" ]' "the socket file is removed"

# A socket left behind (a restart through exec, a crash) is replaced.
"$bin" -c "$t/tiny-edge.conf" 2>>"$t/daemon.log" &
pid=$!
sleep 1
kill -9 "$pid"
wait "$pid" 2>/dev/null
pid=
check '[ -S "$sock" ]' "a killed daemon leaves its socket"
"$bin" -c "$t/tiny-edge.conf" 2>>"$t/daemon.log" &
pid=$!
i=0
until "$bin" publish -s "$sock" clear x 2>/dev/null || [ $i -ge 50 ]; do
	nap
	i=$((i + 1))
done
check '[ $i -lt 50 ]' "the next daemon binds over a stale socket"
kill -INT "$pid"
wait "$pid"
check '[ $? -eq 0 ]' "SIGINT: exit status 0"
pid=

# SIGTERM while the agent waits for a network interface to make its id:
# it stops at once, with status 0.
cat >"$t/noif.conf" <<CONF
c8y.url = example.invalid
agent.state_dir = $t/noif
device.interface = nonexistent0
local.socket =
vitals.interval = 0
CONF
"$bin" -c "$t/noif.conf" 2>>"$t/daemon.log" &
pid=$!
sleep 1
kill -TERM "$pid"
wait_end "$pid" 30
pid=
check '[ $status -eq 0 ]' "SIGTERM during the interface wait: status 0 (got $status)"
check '[ $waited -lt 30 ]' "SIGTERM during the interface wait: stopped within 3 s"

# SIGTERM while the agent waits for the system to stop it after a reboot
# command it ran at start (a firmware update whose reboot did not happen):
# it stops at once, with status 0.
boot=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
if [ -n "$boot" ]; then
	mkdir -p "$t/fw/firmware"
	cat >"$t/fw.conf" <<CONF
c8y.url = example.invalid
device.id = smoke-fw
agent.state_dir = $t/fw
local.socket =
vitals.interval = 0
firmware.version = 1.0
restart.command = /bin/true
restart.timeout = 60
CONF
	echo "trial 1.0 0 0 $boot" >"$t/fw/firmware/state"
	"$bin" -c "$t/fw.conf" 2>"$t/fw.log" &
	pid=$!
	i=0
	until grep -q "waiting up to 60 s" "$t/fw.log" 2>/dev/null || [ $i -ge 50 ]; do
		nap
		i=$((i + 1))
	done
	check 'grep -q "waiting up to 60 s" "$t/fw.log"' "the start-up reboot runs"
	kill -TERM "$pid"
	wait_end "$pid" 30
	pid=
	check '[ $status -eq 0 ]' "SIGTERM during the reboot wait: status 0 (got $status)"
	check '[ $waited -lt 30 ]' "SIGTERM during the reboot wait: stopped within 3 s"

	# The same with SIGCHLD ignored by the parent and a reboot command
	# that fails: the failure is seen (the status is not lost), and the
	# agent starts again instead of waiting.
	sed -i 's|^restart.command = .*|restart.command = /bin/false|' "$t/fw.conf"
	echo "trial 1.0 0 0 $boot" >"$t/fw/firmware/state"
	(trap '' CHLD; exec "$bin" -c "$t/fw.conf") 2>"$t/fw2.log" &
	pid=$!
	i=0
	until grep -q "the command failed" "$t/fw2.log" 2>/dev/null || [ $i -ge 50 ]; do
		nap
		i=$((i + 1))
	done
	check 'grep -q "restart: the command failed (1)" "$t/fw2.log"' "a failed command is seen with SIGCHLD ignored"
	# It may have ended already: under qemu-user the new start cannot
	# run the program again.
	kill -TERM "$pid" 2>/dev/null
	wait_end "$pid" 30
	pid=
	cat "$t/fw.log" "$t/fw2.log" >>"$t/daemon.log"
fi

# As root: a member of local.group may send, another user may not.
if [ "$(id -u)" = 0 ] && command -v su >/dev/null; then
	if command -v groupadd >/dev/null; then
		groupadd te-smoke && useradd -M -G te-smoke te-in && useradd -M te-out
	else
		addgroup te-smoke && adduser -D -H te-in && adduser -D -H te-out &&
			addgroup te-in te-smoke
	fi >/dev/null 2>&1
	users="te-in te-out"
	chmod 711 "$t"
	sed -i 's|^local.group = .*|local.group = te-smoke|' "$t/tiny-edge.conf"
	"$bin" -c "$t/tiny-edge.conf" 2>>"$t/daemon.log" &
	pid=$!
	i=0
	until "$bin" publish -s "$sock" clear x 2>/dev/null || [ $i -ge 50 ]; do
		nap
		i=$((i + 1))
	done
	check '[ "$(stat -c %a:%G "$sock")" = 660:te-smoke ]' "the socket is 0660 for local.group"
	check '[ "$(stat -c %a:%G "$t/run/tiny-edge")" = 750:te-smoke ]' "its directory is 0750 for local.group"
	su -s /bin/sh te-in -c "'$bin' publish -s '$sock' clear x" 2>/dev/null
	check '[ $? -eq 0 ]' "a member of local.group may send"
	su -s /bin/sh te-out -c "'$bin' publish -s '$sock' clear x" 2>/dev/null
	check '[ $? -eq 2 ]' "another user may not"
	kill -TERM "$pid"
	wait_end "$pid" 150
	pid=
fi

if [ $fail -ne 0 ]; then
	echo "--- daemon log" >&2
	cat "$t/daemon.log" >&2
	exit 1
fi
echo "smoke: all checks passed"
