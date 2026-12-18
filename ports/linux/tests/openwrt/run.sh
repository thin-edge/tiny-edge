#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Runs a tiny-edge binary on OpenWrt in a full-system emulator: boots
# OpenWrt's big-endian MIPS Malta image in qemu-system-mips, with the
# binary and the smoke test added to its initramfs, runs the test at the
# end of boot, and powers off.
#
#   ports/linux/tests/openwrt/run.sh <tiny-edge binary for mips>
#
# This covers what qemu-user cannot: there, getifaddrs() never returns for
# a big-endian program on a little-endian host. Here the kernel is
# big-endian too.
#
# Needs qemu-system-mips, curl, cpio, and sha256sum or shasum
# (Linux or macOS). The kernel is downloaded once, checked against its
# SHA-256, and kept in $TEDGE_OPENWRT_CACHE (default:
# ports/linux/dist/openwrt). Exits 0 when every check passes.
set -eu

version=24.10.8
kernel=openwrt-$version-malta-be-vmlinux-initramfs.elf
kernel_sha256=ed4310b92cc1e9aca7ba4d614b27f67dde839ad5678e01088ffd7cdcec11f5e3
url=https://downloads.openwrt.org/releases/$version/targets/malta/be/$kernel
# Boot and test together; the test takes about a minute under emulation.
limit=${TEDGE_OPENWRT_TIMEOUT:-600}

here=$(cd "$(dirname "$0")" && pwd)
linux=$(cd "$here/../.." && pwd)

[ $# -eq 1 ] || {
	sed -n '9p' "$0" | sed 's/^# *//' >&2
	exit 2
}
bin=$1
[ -f "$bin" ] || {
	echo "openwrt: no binary at $bin" >&2
	exit 2
}
command -v qemu-system-mips >/dev/null || {
	echo "openwrt: qemu-system-mips is needed (apt install qemu-system-mips, brew install qemu)" >&2
	exit 2
}

sha256() {
	if command -v sha256sum >/dev/null; then
		sha256sum "$1" | cut -d ' ' -f 1
	else
		shasum -a 256 "$1" | cut -d ' ' -f 1
	fi
}

cache=${TEDGE_OPENWRT_CACHE:-$linux/dist/openwrt}
mkdir -p "$cache"
if [ ! -f "$cache/$kernel" ] || [ "$(sha256 "$cache/$kernel")" != "$kernel_sha256" ]; then
	echo "openwrt: downloading $url"
	curl -fsSL -o "$cache/$kernel.part" "$url"
	got=$(sha256 "$cache/$kernel.part")
	if [ "$got" != "$kernel_sha256" ]; then
		rm -f "$cache/$kernel.part"
		echo "openwrt: $kernel: SHA-256 $got, expected $kernel_sha256" >&2
		exit 1
	fi
	mv "$cache/$kernel.part" "$cache/$kernel"
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/tedge-openwrt-XXXXXX")
qemu=
cleanup() {
	if [ -n "$qemu" ]; then kill "$qemu" 2>/dev/null || true; fi
	rm -rf "$work"
}
trap cleanup EXIT INT TERM

# The overlay: the kernel unpacks it over its built-in initramfs. OpenWrt
# runs /etc/rc.local at the end of boot.
root=$work/root
mkdir -p "$root/etc" "$root/tiny-edge"
cp "$bin" "$root/tiny-edge/tiny-edge"
cp "$linux/tests/test_smoke.sh" "$root/tiny-edge/"
chmod 755 "$root/tiny-edge/tiny-edge"
cat >"$root/tiny-edge/run-tests.sh" <<'EOF'
#!/bin/sh
cd /tiny-edge
echo "== $(uname -m) $(uname -r), $(. /etc/openwrt_release && echo "$DISTRIB_DESCRIPTION")"
echo "== byte order: $(printf '\001\000' | hexdump -e '1/2 "%04x"' 2>/dev/null) (0100 is big-endian)"
./tiny-edge --version
sh ./test_smoke.sh ./tiny-edge
echo "TINY-EDGE-OPENWRT-RESULT: $?"
EOF
cat >"$root/etc/rc.local" <<'EOF'
# Added by tiny-edge's ports/linux/tests/openwrt/run.sh.
sh /tiny-edge/run-tests.sh >/dev/console 2>&1
reboot -f
EOF
# Uncompressed: the kernel has no gzip for an external initramfs.
(cd "$root" && find . | cpio -o -H newc -R 0:0 2>/dev/null) >"$work/overlay.cpio"

# -no-reboot turns the reboot at the end into an exit.
log=$work/console.log
echo "openwrt: booting OpenWrt $version (malta, big-endian MIPS)"
# virtio-rng feeds the kernel's random pool, which otherwise fills slowly
# under emulation and holds up the end of boot.
qemu-system-mips -M malta -m 256 -nographic -vga none -no-reboot -nic none \
	-device virtio-rng-pci \
	-kernel "$cache/$kernel" -initrd "$work/overlay.cpio" \
	-append "console=ttyS0" </dev/null >"$log" 2>&1 &
qemu=$!

waited=0
while kill -0 "$qemu" 2>/dev/null && [ $waited -lt "$limit" ]; do
	sleep 1
	waited=$((waited + 1))
done
if kill -0 "$qemu" 2>/dev/null; then
	kill "$qemu" 2>/dev/null || true
	echo "openwrt: no result within ${limit} s" >&2
fi
wait "$qemu" 2>/dev/null || true
qemu=

# The test's output, from the first line of run-tests.sh.
sed -n '/^== /,/TINY-EDGE-OPENWRT-RESULT/p' "$log" | tr -d '\r'
result=$(tr -d '\r' <"$log" | sed -n 's/^TINY-EDGE-OPENWRT-RESULT: //p' | tail -n 1)
if [ "$result" != 0 ]; then
	echo "openwrt: failed (result: ${result:-none}); the console's last lines:" >&2
	tr -d '\r' <"$log" | tail -n 40 >&2
	exit 1
fi
echo "openwrt: passed in ${waited} s"
