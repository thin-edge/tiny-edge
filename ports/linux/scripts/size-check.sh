#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Compares static tiny-edge binaries with ports/linux/size-budget.txt.
#
#   ports/linux/scripts/size-check.sh <dir> [target...]
#
# <dir> holds the binaries build-static.sh wrote
# (tiny-edge-<version>-<target>). Without targets, every target in the
# budget that has a binary in <dir> is checked. Prints a Markdown table, which CI adds to
# the job summary, and exits with 1 when a binary is over its limit or
# missing.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
version=$(head -n 1 "$here/../../VERSION")
budget=$here/size-budget.txt
dir=${1:?usage: size-check.sh <dir> [target...]}
shift
if [ $# -eq 0 ]; then
	# shellcheck disable=SC2013 # one word per line: the target names
	for t in $(awk '!/^#/ && NF { print $1 }' "$budget"); do
		[ -f "$dir/tiny-edge-$version-$t" ] && set -- "$@" "$t"
	done
	if [ $# -eq 0 ]; then
		echo "size-check.sh: no tiny-edge-$version-<target> in $dir" >&2
		exit 1
	fi
fi

status=0
echo "| Target | Size (bytes) | Limit (bytes) | Used |"
echo "|---|---:|---:|---:|"
for target in "$@"; do
	limit=$(awk -v t="$target" '$1 == t { print $2 }' "$budget")
	bin=$dir/tiny-edge-$version-$target
	if [ -z "$limit" ]; then
		echo "size-check.sh: no limit for $target in $budget" >&2
		status=1
		continue
	fi
	if [ ! -f "$bin" ]; then
		echo "size-check.sh: $bin is missing" >&2
		status=1
		continue
	fi
	size=$(wc -c <"$bin" | tr -d ' ')
	pct=$((size * 100 / limit))
	mark=
	if [ "$size" -gt "$limit" ]; then
		mark=" (over)"
		status=1
		echo "size-check.sh: $target is $size bytes, over its limit of $limit" >&2
	fi
	echo "| $target | $size | $limit | $pct%$mark |"
done
exit $status
