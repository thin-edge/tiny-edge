#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Builds an image for tiny-edge-ab: a gzip'd tar with VERSION at its root.
#
#   make-image.sh <version> [<dir>] [-o <file>]
#
# <dir> holds the application (default: none, an image with only VERSION
# and a demo activate hook). The image is written to <file>, by default
# ./app-<version>.tar.gz, and its name is printed.

set -eu

usage() {
	echo "usage: make-image.sh <version> [<dir>] [-o <file>]" >&2
	exit 2
}

[ $# -ge 1 ] || usage
version=$1
shift
src=
out=
while [ $# -gt 0 ]; do
	case "$1" in
	-o) [ $# -ge 2 ] || usage; out=$2; shift 2 ;;
	-*) usage ;;
	*) src=$1; shift ;;
	esac
done
out=${out:-app-$version.tar.gz}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

if [ -n "$src" ]; then
	[ -d "$src" ] || { echo "make-image.sh: $src: not a directory" >&2; exit 1; }
	cp -R "$src"/. "$work"/
else
	mkdir -p "$work/hooks"
	cat >"$work/hooks/activate" <<'EOF'
#!/bin/sh
# Runs after tiny-edge-ab switches to this slot ($1). A real application
# restarts its services here.
echo "activate: $(head -n 1 "$1/VERSION") in $1"
EOF
	chmod 755 "$work/hooks/activate"
fi
printf '%s\n' "$version" >"$work/VERSION"

tar -czf "$out" -C "$work" .
echo "$out"
