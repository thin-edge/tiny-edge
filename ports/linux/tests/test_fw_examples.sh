#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The example firmware handlers (examples/firmware/handler): app-dir with
# the real tiny-edge-ab, and rauc with a stand-in for the rauc command.
#
#   test_fw_examples.sh <examples/firmware>
set -u

src=$(cd "$1" && pwd) || exit 1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fails=0
mkdir "$work/bin"
PATH=$work/bin:$PATH
export PATH TINY_EDGE_AB_DIR="$work/app"

ok() {
	if "$@" >/dev/null 2>&1; then echo "ok: $*"; else echo "FAIL: $*"; fails=$((fails + 1)); fi
}
refused() {
	want=$1
	shift
	if out=$("$@" 2>&1); then
		echo "FAIL (accepted): $*"
		fails=$((fails + 1))
	elif [ "$(echo "$out" | tail -n 1)" != "$want" ]; then
		echo "FAIL: $*: '$out', not '$want'"
		fails=$((fails + 1))
	else
		echo "ok (refused): $*"
	fi
}
version() {
	got=$(tiny-edge-ab version)
	if [ "$got" = "$1" ]; then echo "ok: version $1"; else echo "FAIL: version $got, not $1"; fails=$((fails + 1)); fi
}

cp "$src/ab-dir/tiny-edge-ab" "$work/bin/"
cd "$work" || exit 1
h=$src/handler/app-dir
for v in 1.0.0 1.1.0; do sh "$src/ab-dir/make-image.sh" $v >/dev/null; done
TINY_EDGE_IMAGE=$work/app-1.0.0.tar.gz
export TINY_EDGE_IMAGE
ok "$h" check
ok "$h" install
ok "$h" verify
ok "$h" commit
version 1.0.0
echo "the line is running" >"$TINY_EDGE_AB_DIR/hold"
refused "updates are on hold: the line is running" "$h" check
rm "$TINY_EDGE_AB_DIR/hold"
TINY_EDGE_IMAGE=$work/app-1.1.0.tar.gz
ok "$h" install
version 1.1.0
mkdir -p "$TINY_EDGE_AB_DIR/current/hooks"
printf '#!/bin/sh\necho "no answer"\nexit 1\n' >"$TINY_EDGE_AB_DIR/current/hooks/health"
chmod 755 "$TINY_EDGE_AB_DIR/current/hooks/health"
refused "no answer" "$h" verify
ok "$h" rollback
version 1.0.0
ok "$h" a-step-of-a-later-version

# The rauc example: the commands it runs.
printf '#!/bin/sh\necho "$*" >>"%s/rauc.log"\n' "$work" >"$work/bin/rauc"
printf '#!/bin/sh\nexit 1\n' >"$work/bin/wget"
chmod 755 "$work/bin/rauc" "$work/bin/wget"
h=$src/handler/rauc
TINY_EDGE_IMAGE="$work/a b"
for step in check install commit rollback a-step-of-a-later-version; do ok "$h" $step; done
refused "my-app does not answer on http://127.0.0.1:8080/health" "$h" verify
printf 'install %s/a b\nstatus mark-good\nstatus mark-bad\n' "$work" >"$work/want"
ok cmp "$work/rauc.log" "$work/want"

if [ "$fails" -ne 0 ]; then
	echo "$fails checks failed"
	exit 1
fi
echo "fw_examples: all checks passed"
