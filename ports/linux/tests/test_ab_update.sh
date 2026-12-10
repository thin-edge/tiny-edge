#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The example A/B installer (examples/firmware/ab-dir): install, commit,
# rollback, version, and the images it must refuse.
#
#   test_ab_update.sh <examples/firmware/ab-dir>

set -u

src=$(cd "$1" && pwd) || exit 1
ab=$src/tiny-edge-ab
mk=$src/make-image.sh
if [ ! -f "$ab" ] || [ ! -f "$mk" ]; then
	echo "no installer in $1"
	exit 1
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export TINY_EDGE_AB_DIR="$work/app"
fails=0

ok() {
	if "$@" >/dev/null 2>&1; then echo "ok: $*"; else echo "FAIL: $*"; fails=$((fails + 1)); fi
}
refused() {
	if "$@" >/dev/null 2>&1; then echo "FAIL (accepted): $*"; fails=$((fails + 1)); else echo "ok (refused): $*"; fi
}
same() {
	if [ "$1" = "$2" ]; then echo "ok: $3"; else echo "FAIL: $3: '$1' is not '$2'"; fails=$((fails + 1)); fi
}

cd "$work" || exit 1
sh "$mk" 1.0.0 >/dev/null
sh "$mk" 1.1.0 >/dev/null

same "$(sh "$ab" version)" 0.0.0 "version before any install"
ok sh "$ab" install app-1.0.0.tar.gz
same "$(sh "$ab" version)" 1.0.0 "version after the install"
ok sh "$ab" commit
ok sh "$ab" install app-1.1.0.tar.gz
same "$(sh "$ab" version)" 1.1.0 "version on trial"
refused sh "$ab" install app-1.0.0.tar.gz
ok sh "$ab" rollback
same "$(sh "$ab" version)" 1.0.0 "version after the rollback"
same "$(readlink "$TINY_EDGE_AB_DIR/current")" "$(cat "$TINY_EDGE_AB_DIR/active")" "current follows active"
refused sh "$ab" rollback
ok sh "$ab" install app-1.1.0.tar.gz
ok sh "$ab" commit
refused sh "$ab" rollback
same "$(sh "$ab" version)" 1.1.0 "version after the commit"

# Images to refuse.
mkdir noversion && echo x >noversion/f && tar -czf noversion.tar.gz -C noversion .
refused sh "$ab" install noversion.tar.gz
echo "not a tar" >junk.tar.gz
refused sh "$ab" install junk.tar.gz
refused sh "$ab" install missing.tar.gz

# A hook that fails keeps the old slot.
mkdir -p badhook/hooks
printf '#!/bin/sh\nexit 3\n' >badhook/hooks/activate
chmod 755 badhook/hooks/activate
sh "$mk" 2.0.0 badhook -o badhook.tar.gz >/dev/null
refused sh "$ab" install badhook.tar.gz
same "$(sh "$ab" version)" 1.1.0 "version after a failed hook"
refused test -f "$TINY_EDGE_AB_DIR/previous"

# Names outside the slot, written with Python's tarfile: tar itself
# strips them when it packs.
if command -v python3 >/dev/null 2>&1; then
	python3 - <<'EOF'
import io, tarfile
for name, member in (("dotdot", "../escape"), ("abs", "/tmp/escape"),
                     ("nested", "x/../../escape")):
    with tarfile.open(name + ".tar.gz", "w:gz") as t:
        for n, d in (("VERSION", b"9\n"), (member, b"x")):
            i = tarfile.TarInfo(n)
            i.size = len(d)
            t.addfile(i, io.BytesIO(d))
EOF
	for f in dotdot abs nested; do
		refused sh "$ab" install "$f.tar.gz"
	done
	refused test -e "$work/escape"
else
	echo "skip: no python3 for the path traversal images"
fi

if [ "$fails" -ne 0 ]; then
	echo "$fails failed"
	exit 1
fi
echo "all passed"
