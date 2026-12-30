#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The download proxy (firmware.download = proxy) against a server that
behaves as Cumulocity does (a token, chunked bodies, ranges), and as a
network does (broken connections, errors, redirects).

    test_fw_proxy.py <tiny-edge-test-fw_proxy>
"""

import concurrent.futures
import hashlib
import http.client
import http.server
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit

PROGRAM = os.path.abspath(sys.argv[1])
TOKEN = "secret-token"
DATA = b"".join(hashlib.sha256(b"%d" % i).digest() for i in range(20000))
ETAG = '"v1"'
MODIFIED = "Mon, 28 Dec 2026 10:00:00 GMT"

failures = 0


def check(what, got, want=True):
    global failures
    if got != want:
        failures += 1
        print(f"FAIL: {what}: {got!r:.200}, not {want!r:.200}")
    else:
        print(f"ok: {what}")


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.log = []      # (path, range, if-range, authorization, connection)
        self.count = {}

    def handle_error(self, request, client_address):
        pass


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def simple(self, code, headers=(), body=b"<html>an error page</html>"):
        self.send_response(code)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        s = self.server
        spec = self.headers.get("Range")
        s.log.append((self.path, spec, self.headers.get("If-Range"),
                      self.headers.get("Authorization"), self.client_address))
        n = s.count[self.path] = s.count.get(self.path, 0) + 1
        if self.path == "/moved":
            return self.simple(302, [("Location", "http://localhost:%d/other"
                                      % s.server_port)])
        if self.path == "/missing":
            return self.simple(404)
        if self.path == "/flaky" and n <= 2:
            return self.simple(503 if n == 1 else 401)
        if self.path != "/other" and \
                self.headers.get("Authorization") != "Bearer " + TOKEN:
            return self.simple(401)
        etag = '"v2"' if self.path == "/changed" and n > 1 else ETAG
        if self.headers.get("If-Range") not in (None, etag, MODIFIED):
            spec = None
        if self.path == "/noranges":
            spec = None
        common = [("ETag", etag), ("Last-Modified", MODIFIED),
                  ("Content-Type", "application/x-image")]
        size = len(DATA)
        ranges = []
        for part in spec[len("bytes="):].split(",") if spec else []:
            a, b = part.strip().split("-")
            if a == "":
                a, b = max(0, size - int(b)), size - 1
            else:
                a, b = int(a), min(int(b) if b else size - 1, size - 1)
            if a < size:
                ranges.append((a, b))
        if spec and not ranges:
            return self.simple(416, [("Content-Range", f"bytes */{size}")])
        if len(ranges) > 1 and self.path == "/onerange":  # as Cumulocity
            return self.simple(422)
        if len(ranges) > 1:
            body = b"".join(b"--X\r\nContent-Range: bytes %d-%d/%d\r\n\r\n%s\r\n"
                            % (a, b, size, DATA[a:b + 1]) for a, b in ranges)
            body += b"--X--\r\n"
            return self.simple(206, [("Content-Type",
                                      "multipart/byteranges; boundary=X")], body)
        body = DATA
        if ranges:
            a, b = ranges[0]
            body = DATA[a:b + 1]
            common.append(("Content-Range", f"bytes {a}-{b}/{size}"))
        self.send_response(206 if ranges else 200)
        for name, value in common:
            self.send_header(name, value)
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        cut = self.path in ("/drops", "/changed")
        if cut:
            body = body[:150000]
        for i in range(0, len(body), 50000):
            piece = body[i:i + 50000]
            self.wfile.write(b"%x\r\n%s\r\n" % (len(piece), piece))
        if cut and (not ranges or ranges[0][0] + len(body) < size):
            self.wfile.flush()
            self.close_connection = True
            self.connection.shutdown(socket.SHUT_RDWR)
            return
        self.wfile.write(b"0\r\n\r\n")


class Proxy:
    def __init__(self, server, path, token=TOKEN):
        self.p = subprocess.Popen(
            [PROGRAM, "serve", f"http://127.0.0.1:{server.server_port}{path}",
             token], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, text=True)
        self.url = self.p.stdout.readline().strip()
        while not self.url.startswith("http://"):  # the log
            self.url = self.p.stdout.readline().strip()
        self.parts = urlsplit(self.url)

    def get(self, headers=None, method="GET", path=None):
        c = http.client.HTTPConnection(self.parts.hostname, self.parts.port,
                                       timeout=60)
        c.request(method, path or self.parts.path, headers=headers or {})
        r = c.getresponse()
        try:
            body = r.read()
        except http.client.IncompleteRead as e:
            body = ("short", len(e.partial))
        c.close()
        return r, body

    def raw(self, text):
        with socket.create_connection((self.parts.hostname,
                                       self.parts.port), 10) as s:
            s.sendall(text)
            data = b""
            while True:
                try:
                    piece = s.recv(65536)
                except ConnectionResetError:
                    return data
                if not piece:
                    return data
                data += piece

    def stop(self):
        out, _ = self.p.communicate(timeout=60)
        return [x for x in out.splitlines() if x.startswith("why:")][0][5:]

    def __enter__(self):
        return self

    def __exit__(self, *args):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()


def ranges(server):
    size = len(DATA)
    with Proxy(server, "/image") as p:
        check("the address is on the loopback interface",
              bool(re.fullmatch(r"http://127\.0\.0\.1:\d+/[0-9a-f]{32}/image",
                                p.url)))
        r, body = p.get()
        check("the whole image", (r.status, body == DATA), (200, True))
        check("its size", r.getheader("Content-Length"), str(size))
        check("ranges are offered", r.getheader("Accept-Ranges"), "bytes")
        check("ETag, Last-Modified, Content-Type",
              (r.getheader("ETag"), r.getheader("Last-Modified"),
               r.getheader("Content-Type")),
              (ETAG, MODIFIED, "application/x-image"))
        r, body = p.get(method="HEAD")
        check("HEAD", (r.status, r.getheader("Content-Length"), body),
              (200, str(size), b""))
        for spec, a, b in (("0-3", 0, 3), ("100-299", 100, 299),
                           (f"{size - 10}-", size - 10, size - 1),
                           ("-7", size - 7, size - 1),
                           (f"5-{size * 2}", 5, size - 1)):
            r, body = p.get({"Range": "bytes=" + spec})
            check(f"bytes={spec}",
                  (r.status, r.getheader("Content-Range"),
                   r.getheader("Content-Length"), body == DATA[a:b + 1]),
                  (206, f"bytes {a}-{b}/{size}", str(b - a + 1), True))
        r, body = p.get({"Range": "bytes=0-1,8-9"})
        check("two ranges", (r.status, r.getheader("Content-Type"),
                             body.count(b"--X\r\n")),
              (206, "multipart/byteranges; boundary=X", 2))
        r, body = p.get({"Range": f"bytes={size}-"})
        check("past the end", (r.status, r.getheader("Content-Range")),
              (416, f"bytes */{size}"))
        r, body = p.get({"Range": "lines=1-2"})
        check("another unit is ignored", (r.status, len(body)), (200, size))
        r, body = p.get({"Range": "bytes=1-2", "If-Range": ETAG})
        check("If-Range that holds", (r.status, len(body)), (206, 2))
        r, body = p.get({"Range": "bytes=1-2", "If-Range": '"old"'})
        check("If-Range that does not", (r.status, len(body)), (200, size))
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            step = size // 24 + 1
            parts = list(pool.map(
                lambda a: p.get({"Range": f"bytes={a}-{a + step - 1}"})[1],
                range(0, size, step)))
        check("24 ranges on 8 connections", b"".join(parts) == DATA)
        check("the token on each request",
              {x[3] for x in server.log}, {"Bearer " + TOKEN})
        check("one connection to the server",
              len({x[4] for x in server.log}), 1)
        check("no failure", p.stop(), "")


def refusals(server):
    with Proxy(server, "/image") as p:
        before = len(server.log)
        for path in ("/", "/image", p.parts.path + "x", "/" + "0" * 32 + "/image"):
            check(f"{path[:12]}: not found", p.get(path=path)[0].status, 404)
        check("POST", p.get(method="POST")[0].status, 405)
        check("not HTTP", p.raw(b"hello\r\n\r\n").split(b"\r\n")[0],
              b"HTTP/1.1 400 Bad Request")
        check("a head without end", p.raw(b"GET / HTTP/1.1\r\n" + b"x" * 5000),
              b"")
        check("nothing reached the server", len(server.log), before)
        host = socket.gethostname()
        try:
            address = socket.gethostbyname(host)
        except OSError:
            address = "127.0.0.1"
        if not address.startswith("127."):
            try:
                socket.create_connection((address, p.parts.port), 2).close()
                check("closed on other interfaces", False)
            except OSError:
                check("closed on other interfaces", True)
        port = p.parts.port
        p.stop()
    try:
        socket.create_connection(("127.0.0.1", port), 2).close()
        check("gone after the update", False)
    except OSError:
        check("gone after the update", True)


def broken(server):
    with Proxy(server, "/drops") as p:
        r, body = p.get()
        check("a connection that breaks 4 times", (r.status, body == DATA),
              (200, True))
        log = [x for x in server.log if x[0] == "/drops"]
        check("continued, not started again",
              [x[1] for x in log][:2], ["bytes=0-", f"bytes=150000-{len(DATA) - 1}"])
        check("only if it is the same image", log[1][2], ETAG)
        # The second connection breaks after the last byte.
        r, body = p.get({"Range": "bytes=1000-300999"})
        check("a break at the very end", (r.status, body == DATA[1000:301000]),
              (206, True))
        check("nothing is asked for after it", server.log[-1][1],
              "bytes=151000-300999")
        r, body = p.get({"Range": "bytes=1000-399999"})
        check("a range that breaks", (r.status, body == DATA[1000:400000]),
              (206, True))
        check("no failure", p.stop(), "")


def changed(server):
    with Proxy(server, "/changed") as p:
        r, body = p.get()
        check("an image that changed meanwhile is not mixed", body[0], "short")
        check("why", p.stop(), "the server cannot continue a broken download")


def errors(server):
    with Proxy(server, "/flaky") as p:
        r, body = p.get()
        check("503, then 401, then the image", (r.status, body == DATA),
              (200, True))
        check("no failure", p.stop(), "")
    with Proxy(server, "/missing") as p:
        r, body = p.get()
        check("404", (r.status, body), (502, b"the server answered 404"))
        check("why", p.stop(), "the server answered 404")
    with Proxy(server, "/onerange") as p:
        r, body = p.get({"Range": "bytes=0-1,8-9"})
        check("two ranges where one is allowed: everything",
              (r.status, body == DATA), (200, True))
        check("no failure", p.stop(), "")
    with Proxy(server, "/noranges") as p:
        r, body = p.get({"Range": "bytes=5-6"})
        check("a server without ranges", (r.status, body == DATA), (200, True))
        r, body = p.get(method="HEAD")
        check("HEAD without ranges", (r.status, body), (200, b""))
        p.stop()


def redirect(server):
    with Proxy(server, "/moved") as p:
        r, body = p.get()
        r2, body2 = p.get({"Range": "bytes=2-5"})
        check("a redirect", (body == DATA, body2 == DATA[2:6]), (True, True))
        p.stop()
    check("no token for another host",
          {x[3] for x in server.log if x[0] == "/other"}, {None})
    check("the detour only once",
          len([x for x in server.log if x[0] == "/moved"]), 1)


def updates(server):
    """The whole flow, through the core and the handler."""
    # The core has no token here: /other asks for none.
    url = f"http://127.0.0.1:{server.server_port}"
    with tempfile.TemporaryDirectory() as d:
        os.chmod(d, 0o755)
        handler = os.path.join(d, "handler")
        with open(handler, "w") as f:
            f.write(f"""#!{sys.executable}
import os, sys, urllib.request
if sys.argv[1] == "install":
    try:
        data = urllib.request.urlopen(os.environ["TINY_EDGE_IMAGE"]).read()
    except Exception as e:
        sys.exit("the installer failed: %s" % e)
    open({d!r} + "/slot", "wb").write(data)
""")
        os.chmod(handler, 0o755)

        def run(path):
            p = subprocess.run([PROGRAM, "update", url + path, d, handler],
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                               text=True, timeout=60, check=False)
            return p.stdout.splitlines()[-1]
        check("the reason is the cause", run("/missing"),
              "failed: install failed: the server answered 404")
        check("an update", run("/other"), "reset")
        with open(os.path.join(d, "slot"), "rb") as f:
            check("the installer has the image", f.read() == DATA)
        names = [n for _, _, files in os.walk(d) for n in files]
        check("the image was not stored", [n for n in names if "image" in n], [])


def main():
    def run(part):
        server = Server()
        threading.Thread(target=server.serve_forever, daemon=True).start()
        started = time.monotonic()
        part(server)
        print(f"-- {part.__name__}: {time.monotonic() - started:.1f} s")
        server.shutdown()
    with concurrent.futures.ThreadPoolExecutor(7) as pool:
        for f in [pool.submit(run, part) for part in (
                ranges, refusals, broken, changed, errors, redirect, updates)]:
            f.result()
    if failures:
        sys.exit(f"{failures} checks failed")
    print("fw_proxy: all checks passed")


main()
