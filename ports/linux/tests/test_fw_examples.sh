#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The example firmware handlers (examples/firmware/handler): app-dir with
# the real tiny-edge-ab, the others with stand-ins for the installers'
# commands, and http with a small HTTP server.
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

# The handlers for real installers: the commands they run, against stand-ins
# that log their arguments and exit with $work/<name>.rc.
stub() {
	cat >"$work/bin/$1" <<STUB
#!/bin/sh
echo "$1 \$*" >>"$work/log"
[ ! -f "$work/$1.out" ] || cat "$work/$1.out"
exit \$(cat "$work/$1.rc" 2>/dev/null || echo 0)
STUB
	chmod 755 "$work/bin/$1"
}
logged() {
	printf "$1" >"$work/want"
	ok cmp "$work/log" "$work/want"
	: >"$work/log"
}
hook() {
	printf '#!/bin/sh\necho "%s"\nexit %s\n' "$2" "$3" >"$work/hooks/firmware-$1"
	chmod 755 "$work/hooks/firmware-$1"
}
no_hooks() { chmod 644 "$work/hooks/firmware-check" "$work/hooks/firmware-verify"; }
TINY_EDGE_HOOKS=$work/hooks
export TINY_EDGE_HOOKS
mkdir "$work/hooks"
printf image >"$work/image"
TINY_EDGE_IMAGE=$work/image
steps="check install verify commit rollback a-step-of-a-later-version"

for tool in rauc mender-update; do
	stub $tool
	h=$src/handler/${tool%-update}
	for step in $steps; do ok "$h" $step; done
	if [ $tool = rauc ]; then
		logged "rauc install $work/image\nrauc status mark-good\nrauc status mark-bad\n"
	else
		logged "mender-update install $work/image\nmender-update commit\nmender-update rollback\n"
	fi
	hook check "the machine is running" 1
	hook verify "my-app does not answer" 1
	refused "the machine is running" "$h" check
	refused "my-app does not answer" "$h" verify
	no_hooks
	echo "bad signature" >"$work/$tool.out"
	echo 1 >"$work/$tool.rc"
	refused "bad signature" "$h" install
	refused "bad signature" "$h" commit
	: >"$work/log"
done
# "No update in progress": committed or rolled back by an earlier try.
echo 2 >"$work/mender-update.rc"
ok "$h" commit
ok "$h" rollback
refused "bad signature" "$h" install
# The command's name before Mender 4.
mv "$work/bin/mender-update" "$work/bin/not-mender-update"
: >"$work/log"
stub mender
ok "$h" install
logged "mender install $work/image\n"

stub sysupgrade
stub reboot
h=$src/handler/openwrt
TINY_EDGE_STAGED=$work/staged/sysupgrade.bin TINY_EDGE_REBOOT=$work/bin/reboot
export TINY_EDGE_STAGED TINY_EDGE_REBOOT
echo /etc/config/network >"$work/sysupgrade.out"
refused "sysupgrade would not keep /etc/tiny-edge: add it to /etc/sysupgrade.conf" "$h" check
echo /etc/tiny-edge/state/key >>"$work/sysupgrade.out"
ok "$h" check
echo "Image check failed." >"$work/sysupgrade.out"
echo 1 >"$work/sysupgrade.rc"
refused "Image check failed." "$h" install
ok test -f "$work/image"
echo 0 >"$work/sysupgrade.rc"
: >"$work/log"
ok "$h" install
ok "$h" reboot
logged "sysupgrade -T $work/image\nsysupgrade $work/staged/sysupgrade.bin\n"
# After the flash /tmp is new, so a later reboot only reboots.
mv "$work/staged/sysupgrade.bin" "$work/image"
hook verify "no answer" 1
for step in verify commit a-step-of-a-later-version reboot; do ok "$h" $step; done
refused "OpenWrt has one image: there is nothing to roll back to" "$h" rollback
logged "reboot \n"

# The http handler, against a small updater.
if command -v curl >/dev/null && command -v python3 >/dev/null; then
	cat >"$work/updater.py" <<'PY'
import http.server
import os
import socketserver
import sys

answers = {"/fw/check": (409, "held\nthe line is running\n"),
           "/fw/verify": (404, "<html>not found</html>"),
           "/fw/commit": (404, ""), "/fw/rollback": (204, "")}


class Updater(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        code, text = answers.get(self.path, (404, ""))
        if self.path == "/fw/install":
            good = ((body == b"image" or not body and
                     self.headers["X-Firmware-Url"] == "http://127.0.0.1:1/x")
                    and
                    self.headers["X-Firmware-Old-Version"] == "1.0" and
                    self.headers["X-Firmware-New-Version"] == "1.1")
            code, text = (200, "installed") if good else (400, "bad request")
        self.send_response(code)
        if code != 204:
            self.send_header("Content-Length", str(len(text)))
        self.end_headers()
        self.wfile.write(text.encode())

    def log_message(self, *args):
        pass


# Not HTTPServer: it looks up its own name first, which can take longer than
# the wait below on macOS.
server = socketserver.TCPServer(("127.0.0.1", 0), Updater)
with open(sys.argv[1] + ".part", "w") as f:
    f.write("url=http://127.0.0.1:%d/fw\n" % server.server_address[1])
os.rename(sys.argv[1] + ".part", sys.argv[1])
server.serve_forever()
PY
	TINY_EDGE_HTTP_CONF=$work/http.conf TINY_EDGE_OLD_VERSION=1.0 TINY_EDGE_NEW_VERSION=1.1
	export TINY_EDGE_HTTP_CONF TINY_EDGE_OLD_VERSION TINY_EDGE_NEW_VERSION
	python3 "$work/updater.py" "$work/http.conf" &
	updater=$!
	trap 'kill $updater 2>/dev/null; rm -rf "$work"' EXIT
	tries=0
	while [ ! -f "$work/http.conf" ] && [ $tries -lt 20 ]; do sleep 1; tries=$((tries + 1)); done
	h=$src/handler/http
	refused "the line is running" "$h" check
	for step in install verify rollback a-step-of-a-later-version; do ok "$h" $step; done
	refused "the updater answered 404" "$h" commit
	printf other >"$work/image"
	refused "bad request" "$h" install
	TINY_EDGE_IMAGE=http://127.0.0.1:1/x
	ok "$h" install
	for v in openwrt:sysupgrade app-dir:tiny-edge-ab; do
		refused "${v#*:} needs firmware.download = file" "$src/handler/${v%:*}" install
	done
	kill $updater
	wait $updater 2>/dev/null
	refused "no answer from the updater at $(sed 's/^url=//' "$work/http.conf")" "$h" verify
else
	echo "skipped: the http handler (needs curl and python3)"
fi

if [ "$fails" -ne 0 ]; then
	echo "$fails checks failed"
	exit 1
fi
echo "fw_examples: all checks passed"
