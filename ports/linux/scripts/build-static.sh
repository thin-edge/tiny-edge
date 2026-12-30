#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Cross-builds static tiny-edge binaries with zig cc and musl, and prints
# each one's size.
#
#   ports/linux/scripts/build-static.sh [options] [target...]
#
# Targets: x86_64 aarch64 armv7 armv6 mipsel mips (the default: all six).
#
#   -o <dir>     where the binaries go (default: ports/linux/dist)
#   -b <dir>     where the build directories go (default: <out>/build)
#   -D<var=val>  passed to CMake, for example -DTEDGE_REMOTE_ACCESS=OFF
#   -l           link-time optimization (TEDGE_LINUX_LTO=ON)
#   -a           also write tiny-edge-<version>-<target>.tar.gz with the
#                binary, the packaging files, and the README
#
# Needs zig (tested with 0.17.1) and CMake 3.20 or later; mbedTLS
# is fetched once and shared by every target. Each binary is
# <out>/tiny-edge-<version>-<target>.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$here/../.." && pwd)
version=$(head -n 1 "$root/VERSION")
out=$here/dist
build=
archive=0
lto=OFF
extra=

while getopts "o:b:D:la" opt; do
	case $opt in
	o) out=$OPTARG ;;
	b) build=$OPTARG ;;
	D) extra="$extra -D$OPTARG" ;;
	l) lto=ON ;;
	a) archive=1 ;;
	*)
		sed -n '4,20p' "$0" >&2
		exit 2
		;;
	esac
done
shift $((OPTIND - 1))
[ $# -gt 0 ] || set -- x86_64 aarch64 armv7 armv6 mipsel mips
mkdir -p "$out"
out=$(cd "$out" && pwd)
[ -n "$build" ] || build=$out/build
mkdir -p "$build"
build=$(cd "$build" && pwd)

command -v zig >/dev/null || {
	echo "build-static.sh: zig is not on the PATH" >&2
	exit 1
}
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

# <target> -> zig triple, -mcpu, extra flags.
target_flags() {
	case $1 in
	x86_64) echo "x86_64-linux-musl baseline" ;;
	aarch64) echo "aarch64-linux-musl baseline" ;;
	# Thumb-2 and VFPv3-D16: i.MX 6, AM335x, STM32MP1.
	armv7) echo "arm-linux-musleabihf generic+v7a+vfp3d16+thumb2" ;;
	# The Raspberry Pi Zero and 1.
	armv6) echo "arm-linux-musleabihf arm1176jzf_s" ;;
	# OpenWrt routers (MT7621, MT7628): MIPS32r2, soft-float.
	mipsel) echo "mipsel-linux-musleabi mips32r2 -msoft-float" ;;
	# Big-endian OpenWrt routers (Atheros/QCA ath79): MIPS32r2, soft-float.
	mips) echo "mips-linux-musleabi mips32r2 -msoft-float" ;;
	*) return 1 ;;
	esac
}

sizes=""
for target in "$@"; do
	if ! flags=$(target_flags "$target"); then
		echo "build-static.sh: unknown target $target" >&2
		exit 2
	fi
	# shellcheck disable=SC2086
	set -- $flags
	triple=$1
	cpu=$2
	shift 2
	tflags="$*"
	dir=$build/$target
	echo "== $target ($triple, $cpu)"
	# shellcheck disable=SC2086
	cmake -S "$here" -B "$dir" \
		-DCMAKE_TOOLCHAIN_FILE="$here/cmake/zig.cmake" \
		-DTEDGE_ZIG_TARGET="$triple" -DTEDGE_ZIG_CPU="$cpu" \
		-DTEDGE_ZIG_FLAGS="$tflags" \
		-DCMAKE_BUILD_TYPE=MinSizeRel \
		-DTEDGE_LINUX_STATIC=ON -DTEDGE_LINUX_STRIP=ON \
		-DTEDGE_LINUX_LTO=$lto -DTEDGE_LINUX_TESTS=OFF \
		-DTEDGE_MBEDTLS_FETCH=ON \
		-DFETCHCONTENT_BASE_DIR="$build/_deps" \
		$extra >"$dir.log" 2>&1 || {
		tail -n 30 "$dir.log" >&2
		echo "build-static.sh: $target: configure failed ($dir.log)" >&2
		exit 1
	}
	cmake --build "$dir" --target tiny-edge -j "$jobs" >>"$dir.log" 2>&1 || {
		tail -n 30 "$dir.log" >&2
		echo "build-static.sh: $target: build failed ($dir.log)" >&2
		exit 1
	}
	bin=$out/tiny-edge-$version-$target
	cp "$dir/tiny-edge" "$bin"
	size=$(wc -c <"$bin" | tr -d ' ')
	sizes="$sizes$target $size
"
	if [ $archive -eq 1 ]; then
		stage=$build/stage-$target/tiny-edge-$version-$target
		rm -rf "$stage"
		mkdir -p "$stage"
		cp "$bin" "$stage/tiny-edge"
		cp "$here/packaging/tiny-edge.conf" "$here/packaging/tiny-edge.service" \
			"$here/packaging/tiny-edge.init" "$here/README.md" "$stage/"
		tar -C "$(dirname "$stage")" -czf "$bin.tar.gz" "$(basename "$stage")"
	fi
done

echo
printf '%-8s %10s\n' target bytes
printf '%s' "$sizes" | while read -r t s; do
	printf '%-8s %10s\n' "$t" "$s"
done
