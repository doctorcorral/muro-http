#!/usr/bin/env python3
"""Gzip content-coding on a real hello server.

usage: test_gzip.py HELLO_BIN [HELLO_REF_BIN] [HELLO_TLS_BIN]

HELLO_BIN and HELLO_REF_BIN get the full socket suite. HELLO_TLS_BIN
gets one compressed response over TLS, and one over HTTP/2 when the
module can import c/test_h2_tls.py.
"""

import os
import select
import socket
import subprocess
import sys
import tempfile
import zlib

HOST = "127.0.0.1"
results = []


class Fail(Exception):
    pass


def check(name, fn):
    try:
        fn()
    except Exception as e:
        results.append((name, False))
        print("FAIL %s: %s: %s" % (name, type(e).__name__, e))
        return
    results.append((name, True))
    print("PASS %s" % name)


def original(n, pad="json"):
    if pad == "bin":
        return bytes(((i * 131 + 17) & 255) for i in range(n))
    pre = b'{"ok":true,"pad":"'
    suf = b'"}'
    if n < len(pre) + len(suf):
        return b"x" * n
    return pre + b"a" * (n - len(pre) - len(suf)) + suf


def clean_env(extra=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("MURO_")}
    if extra:
        env.update(extra)
    return env


class Srv:
    def __init__(self, binary, args, env=None):
        self.proc = subprocess.Popen(
            [binary, "--bind", HOST, "--port", "0", "--drain-ms", "400"] + list(args),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=clean_env(env),
        )
        ready, _, _ = select.select([self.proc.stdout], [], [], 10)
        if not ready:
            self.stop()
            raise Fail("no listen banner")
        line = self.proc.stdout.readline().decode("ascii", "replace").strip()
        if not line.startswith("listening "):
            err = self.stop_err()
            raise Fail("banner %r stderr %r" % (line, err))
        self.port = int(line.split()[-1])

    def stop_err(self):
        if self.proc.poll() is None:
            self.proc.send_signal(15)
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        err = b""
        if self.proc.stderr:
            err = self.proc.stderr.read()
        return self.proc.returncode, err.decode("utf-8", "replace")

    def stop(self):
        rc, err = self.stop_err()
        if "Sanitizer" in err or "runtime error" in err:
            raise Fail("sanitizer exit %s: %s" % (rc, err[-500:]))
        if rc != 0:
            raise Fail("exit %s stderr %s" % (rc, err[-500:]))
        return rc


def connect(port):
    s = socket.create_connection((HOST, port), timeout=5)
    s.settimeout(5)
    return s


def _need(buf, sock, n):
    while len(buf) < n:
        c = sock.recv(max(1, n - len(buf)))
        if not c:
            break
        buf += c
    return buf


def _headers(sock, buf):
    while b"\r\n\r\n" not in buf:
        c = sock.recv(4096)
        if not c:
            break
        buf += c
        if len(buf) > 1024 * 1024:
            break
    if b"\r\n\r\n" not in buf:
        raise Fail("short headers %r" % buf[:200])
    head, _, rest = buf.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    parts = lines[0].split(b" ")
    if len(parts) < 2:
        raise Fail("status line %r" % lines[0])
    status = int(parts[1])
    hdrs = {}
    for ln in lines[1:]:
        name, _, val = ln.partition(b":")
        hdrs.setdefault(name.lower(), []).append(val.strip())
    return status, hdrs, rest


def _chunked(sock, buf):
    out = b""
    while True:
        while b"\r\n" not in buf:
            c = sock.recv(4096)
            if not c:
                raise Fail("chunk line %r" % buf[:80])
            buf += c
        line, _, buf = buf.partition(b"\r\n")
        size = int(line.split(b";", 1)[0], 16)
        if size == 0:
            while b"\r\n" not in buf:
                c = sock.recv(4096)
                if not c:
                    break
                buf += c
            if buf.startswith(b"\r\n"):
                buf = buf[2:]
            return out, buf
        buf = _need(buf, sock, size + 2)
        out += buf[:size]
        if buf[size : size + 2] != b"\r\n":
            raise Fail("chunk crlf")
        buf = buf[size + 2 :]


def read_response(sock, buf=b"", head=False):
    status, hdrs, rest = _headers(sock, buf)
    if head:
        return status, hdrs, b"", rest
    te = b",".join(hdrs.get(b"transfer-encoding", [])).lower()
    if b"chunked" in te:
        body, rest = _chunked(sock, rest)
        return status, hdrs, body, rest
    if b"content-length" in hdrs:
        n = int(hdrs[b"content-length"][0])
        rest = _need(rest, sock, n)
        if len(rest) < n:
            raise Fail("short body %d want %d" % (len(rest), n))
        return status, hdrs, rest[:n], rest[n:]
    return status, hdrs, rest, b""


def one_value(hdrs, name):
    vals = hdrs.get(name.lower(), [])
    if len(vals) != 1:
        raise Fail("%s count %d %r" % (name, len(vals), vals))
    return vals[0]


def maybe(hdrs, name):
    return hdrs.get(name.lower(), [])


def decode_gzip(body):
    return zlib.decompress(body, 16 + zlib.MAX_WBITS)


def request(port, path, ae=None, method="GET", body=b"", extra=b"", head=False, close=False):
    lines = ["%s %s HTTP/1.1" % (method, path), "Host: t"]
    if ae is not None:
        if isinstance(ae, (list, tuple)):
            for item in ae:
                lines.append("Accept-Encoding: %s" % item)
        else:
            lines.append("Accept-Encoding: %s" % ae)
    if close:
        lines.append("Connection: close")
    if body:
        lines.append("Content-Length: %d" % len(body))
    raw = ("\r\n".join(lines) + "\r\n\r\n").encode("ascii") + extra + body
    s = connect(port)
    try:
        s.sendall(raw)
        status, hdrs, got, _ = read_response(s, head=head)
    finally:
        s.close()
    return status, hdrs, got


def assert_gzip(status, hdrs, got, n, pad="json", code=200, ctype=b"application/json"):
    if status != code:
        raise Fail("status %s want %s headers %r" % (status, code, hdrs))
    if one_value(hdrs, b"content-encoding") != b"gzip":
        raise Fail("encoding %r" % hdrs.get(b"content-encoding"))
    if one_value(hdrs, b"content-type") != ctype:
        raise Fail("type %r" % hdrs.get(b"content-type"))
    if int(one_value(hdrs, b"content-length")) != len(got):
        raise Fail("length header %r body %d" % (hdrs.get(b"content-length"), len(got)))
    plain = decode_gzip(got)
    want = original(n, pad)
    if plain != want:
        raise Fail("round trip %d != %d" % (len(plain), len(want)))
    vary = b", ".join(maybe(hdrs, b"vary"))
    if b"Accept-Encoding" not in vary and vary.strip() != b"*":
        raise Fail("vary %r" % maybe(hdrs, b"vary"))


def assert_plain(status, hdrs, got, n, pad="json", code=200, vary=True, ctype=b"application/json"):
    if status != code:
        raise Fail("status %s want %s headers %r" % (status, code, hdrs))
    if b"content-encoding" in hdrs:
        raise Fail("unexpected encoding %r" % hdrs[b"content-encoding"])
    if ctype is not None:
        if one_value(hdrs, b"content-type") != ctype:
            raise Fail("type %r" % hdrs.get(b"content-type"))
    elif b"content-type" in hdrs:
        raise Fail("type present %r" % hdrs[b"content-type"])
    if got != original(n, pad):
        raise Fail("body %d want %d" % (len(got), n))
    if b"content-length" in hdrs and int(one_value(hdrs, b"content-length")) != len(got):
        raise Fail("length %r" % hdrs.get(b"content-length"))
    has = b"vary" in hdrs
    if vary and not has:
        raise Fail("missing vary")
    if not vary and has:
        raise Fail("unexpected vary %r" % hdrs[b"vary"])


def vary_text(hdrs):
    return b", ".join(maybe(hdrs, b"vary"))


def suite(port):
    samples = [
        ("gzip", True),
        ("GZIP", True),
        ("x-gzip", True),
        ("gzip, br", True),
        ("br, gzip;q=0.5", True),
        ("gzip;q=0", False),
        ("gzip;q=0.000", False),
        ("gzip;q=0.001", True),
        ("gzip ; q = 0.8", True),
        ("gzip ; q=0.8", True),
        ("gzip;q=1.0", True),
        ("gzip;q=1.001", False),
        ("gzip;q=", False),
        ("gzip;Q=0.8", True),
        ("*", True),
        ("*;q=0", False),
        ("gzip;q=0, *", False),
        ("*;q=0, gzip", True),
        ("identity", False),
        ("br", False),
        ("", False),
        ("gzip;q=0.5;foo=bar", True),
        ("gzip;q=0, gzip;q=0.5", True),
        ("x-gzip;q=0, *", False),
        ("gzip;q=1.001, *", True),
        ("gzip;q=0.5;q=0.8", False),
        ("gzip;q=0.5;q=0", False),
        ("gzip;q=0.5;q=0.8, *", True),
    ]
    for value, yes in samples:
        status, hdrs, got = request(port, "/gz/1000", ae=value)
        if yes:
            assert_gzip(status, hdrs, got, 1000)
        else:
            assert_plain(status, hdrs, got, 1000, vary=True)

    status, hdrs, got = request(port, "/gz/1000", ae=["br", "gzip"])
    assert_gzip(status, hdrs, got, 1000)
    status, hdrs, got = request(port, "/gz/1000", ae=["gzip;q=0", "*"])
    assert_plain(status, hdrs, got, 1000, vary=True)

    junk = "Z" * 4096
    status, hdrs, got = request(port, "/gz/1000", ae=junk)
    assert_plain(status, hdrs, got, 1000, vary=True)

    status, hdrs, got = request(port, "/gz/1000", ae=None)
    assert_plain(status, hdrs, got, 1000, vary=True)

    for n in (255, 256, 4096, 50000, 65000):
        status, hdrs, got = request(port, "/gz/%d" % n, ae="gzip")
        if n < 256:
            assert_plain(status, hdrs, got, n, vary=False)
        else:
            assert_gzip(status, hdrs, got, n)

    status, hdrs, got = request(port, "/gz/256?pad=bin", ae="gzip")
    assert_plain(status, hdrs, got, 256, pad="bin", vary=True)

    status, hdrs, got = request(port, "/gz/1000", method="HEAD", ae="gzip", head=True)
    if status != 200:
        raise Fail("head status %s" % status)
    if b"content-encoding" in hdrs:
        raise Fail("head encoding %r" % hdrs[b"content-encoding"])
    if b"Accept-Encoding" not in vary_text(hdrs):
        raise Fail("head vary %r" % hdrs.get(b"vary"))
    if int(one_value(hdrs, b"content-length")) != 1000:
        raise Fail("head length %r" % hdrs.get(b"content-length"))
    if got:
        raise Fail("head body %r" % got)

    for code in (204, 205, 206, 304, 416):
        status, hdrs, got = request(port, "/gz/1000?status=%d" % code, ae="gzip")
        if status != code:
            raise Fail("status query %s got %s" % (code, status))
        if b"content-encoding" in hdrs:
            raise Fail("%s encoding %r" % (code, hdrs[b"content-encoding"]))
        if b"vary" in hdrs:
            raise Fail("%s vary %r" % (code, hdrs[b"vary"]))

    status, hdrs, got = request(port, "/gz/1000?status=404", ae="gzip")
    assert_gzip(status, hdrs, got, 1000, code=404)

    status, hdrs, got = request(port, "/gz/1000?ce=deflate", ae="gzip")
    if status != 200 or one_value(hdrs, b"content-encoding") != b"deflate":
        raise Fail("existing encoding %s %r" % (status, hdrs.get(b"content-encoding")))
    if b"vary" in hdrs:
        raise Fail("existing encoding vary %r" % hdrs[b"vary"])
    if got != original(1000):
        raise Fail("deflate body changed")

    for q in ("cc=no-transform", "cc=mixed", "ct=png", "ct=none", "ct=bin", "ct=sse", "cr=1"):
        path = "/gz/1000?" + q
        ctype = b"application/json"
        vary = False
        if q == "ct=png":
            ctype = b"image/png"
        elif q == "ct=bin":
            ctype = b"application/octet-stream"
        elif q == "ct=sse":
            ctype = b"text/event-stream"
        elif q == "ct=none":
            ctype = None
        status, hdrs, got = request(port, path, ae="gzip")
        assert_plain(status, hdrs, got, 1000, vary=vary, ctype=ctype)

    for q, ctype in (
        ("ct=text", b"text/plain"),
        ("ct=plus", b"application/problem+json"),
        ("ct=xml", b"image/svg+xml"),
        ("ct=js", b"application/javascript"),
        ("ct=xhtml", b"application/xhtml+xml"),
        ("ct=axml", b"application/xml"),
    ):
        status, hdrs, got = request(port, "/gz/1000?" + q, ae="gzip")
        assert_gzip(status, hdrs, got, 1000, ctype=ctype)

    for pull, chunked in (("open", True), ("len", False)):
        s = connect(port)
        try:
            s.sendall(
                ("GET /gz/1000?pull=%s HTTP/1.1\r\nHost: t\r\nAccept-Encoding: gzip\r\n\r\n" % pull).encode(
                    "ascii"
                )
            )
            status, hdrs, got, _ = read_response(s)
        finally:
            s.close()
        if status != 200 or got != b"p" * 300:
            raise Fail("pull %s status %s len %d" % (pull, status, len(got)))
        if b"content-encoding" in hdrs or b"vary" in hdrs:
            raise Fail("pull %s headers %r" % (pull, hdrs))
        te = b",".join(maybe(hdrs, b"transfer-encoding")).lower()
        if chunked and b"chunked" not in te:
            raise Fail("pull open not chunked %r" % hdrs)
        if not chunked and b"chunked" in te:
            raise Fail("pull len chunked %r" % hdrs)

    status, hdrs, got = request(port, "/gz/1000?etag=strong", ae="gzip")
    assert_gzip(status, hdrs, got, 1000)
    if one_value(hdrs, b"etag") != b'W/"gz"':
        raise Fail("strong etag %r" % hdrs.get(b"etag"))
    status, hdrs, got = request(port, "/gz/1000?etag=weak", ae="gzip")
    assert_gzip(status, hdrs, got, 1000)
    if one_value(hdrs, b"etag") != b'W/"gz"':
        raise Fail("weak etag %r" % hdrs.get(b"etag"))
    status, hdrs, got = request(port, "/gz/1000?etag=strong")
    assert_plain(status, hdrs, got, 1000, vary=True)
    if one_value(hdrs, b"etag") != b'"gz"':
        raise Fail("uncompressed etag %r" % hdrs.get(b"etag"))

    status, hdrs, got = request(port, "/gz/1000?vary=lang", ae="gzip")
    assert_gzip(status, hdrs, got, 1000)
    text = vary_text(hdrs)
    if text != b"Accept-Language, Accept-Encoding":
        raise Fail("merged vary %r" % text)
    status, hdrs, got = request(port, "/gz/1000?vary=ae", ae="gzip")
    if vary_text(hdrs) != b"Accept-Encoding":
        raise Fail("duplicate vary %r" % vary_text(hdrs))
    status, hdrs, got = request(port, "/gz/1000?vary=star", ae="gzip")
    if vary_text(hdrs) != b"*":
        raise Fail("star vary %r" % vary_text(hdrs))
    status, hdrs, got = request(port, "/gz/1000?vary=both", ae=None)
    if vary_text(hdrs) != b"Accept-Language, Accept-Encoding":
        raise Fail("both vary %r" % vary_text(hdrs))
    for q in ("vary=empty", "vary=blank"):
        status, hdrs, got = request(port, "/gz/1000?" + q, ae="gzip")
        assert_gzip(status, hdrs, got, 1000)
        text = vary_text(hdrs)
        if text != b"Accept-Encoding":
            raise Fail("%s vary %r" % (q, text))
        if text.startswith(b",") or b",," in text:
            raise Fail("%s leading comma %r" % (q, text))

    status, hdrs, got = request(port, "/", ae="gzip")
    if status != 200 or got != b"hello\n" or b"content-encoding" in hdrs or b"vary" in hdrs:
        raise Fail("GET / changed %s %r %r" % (status, got, hdrs))
    status, hdrs, got = request(port, "/", method="HEAD", head=True)
    if status != 405 or int(one_value(hdrs, b"content-length")) != 7:
        raise Fail("HEAD / %s %r" % (status, hdrs))
    status, hdrs, got = request(port, "/", method="POST", body=b"abcdef")
    if status != 200 or got != b"hello\n":
        raise Fail("POST / %s %r" % (status, got))

    s = connect(port)
    try:
        bursts = [
            ("gzip", True, False),
            (None, False, False),
            ("gzip;q=0", False, False),
            ("br", False, False),
            ("gzip", True, False),
            ("gzip", False, True),
            ("identity", False, False),
            ("gzip, br", True, False),
        ]
        raw = b""
        for ae, _yes, is_head in bursts:
            method = "HEAD" if is_head else "GET"
            line = "%s /gz/1000 HTTP/1.1\r\nHost: t\r\n" % method
            if ae is not None:
                line += "Accept-Encoding: %s\r\n" % ae
            raw += line.encode("ascii") + b"\r\n"
        s.sendall(raw)
        buf = b""
        for i, (ae, yes, is_head) in enumerate(bursts):
            status, hdrs, got, buf = read_response(s, buf, head=is_head)
            if is_head:
                if status != 200 or got or b"content-encoding" in hdrs:
                    raise Fail("pipe head %s %r" % (status, hdrs))
                if b"Accept-Encoding" not in vary_text(hdrs):
                    raise Fail("pipe head vary")
                continue
            if yes:
                assert_gzip(status, hdrs, got, 1000)
            else:
                assert_plain(status, hdrs, got, 1000, vary=True)
    finally:
        s.close()

    s = connect(port)
    try:
        for ae, yes in (("gzip", True), (None, False), ("br, gzip", True)):
            line = "GET /gz/800 HTTP/1.1\r\nHost: t\r\n"
            if ae is not None:
                line += "Accept-Encoding: %s\r\n" % ae
            s.sendall(line.encode("ascii") + b"\r\n")
            status, hdrs, got, _ = read_response(s)
            if yes:
                assert_gzip(status, hdrs, got, 800)
            else:
                assert_plain(status, hdrs, got, 800, vary=True)
    finally:
        s.close()

    status, hdrs, got = request(port, "/gz/1000", ae="gzip", close=True)
    assert_gzip(status, hdrs, got, 1000)
    if one_value(hdrs, b"connection").lower() != b"close":
        raise Fail("connection %r" % hdrs.get(b"connection"))

    status, hdrs, got = request(port, "/gz/1000", method="POST", body=b"xyzzy", ae="gzip")
    assert_gzip(status, hdrs, got, 1000)

    s = connect(port)
    try:
        s.settimeout(2)
        s.sendall(
            b"GET /gz/200000 HTTP/1.1\r\nHost: t\r\nAccept-Encoding: gzip\r\nConnection: close\r\n\r\n"
        )
        data = b""
        try:
            while True:
                c = s.recv(65536)
                if not c:
                    break
                data += c
        except socket.timeout:
            pass
    finally:
        s.close()
    if b"Content-Encoding: gzip" in data and data.startswith(b"HTTP/1.1 200"):
        raise Fail("200000 was gzipped: %r" % data[:180])
    status, hdrs, got = request(port, "/gz/256", ae="gzip")
    assert_gzip(status, hdrs, got, 256)


def write_limit(binary):
    fd, path = tempfile.mkstemp(prefix="muro-gz-writes-")
    os.close(fd)
    try:
        srv = Srv(
            binary,
            ["--gzip"],
            env={"MURO_TEST_WRITE_LIMIT": "8", "MURO_TEST_WRITE_LOG": path},
        )
        try:
            status, hdrs, got = request(srv.port, "/gz/4096", ae="gzip")
            assert_gzip(status, hdrs, got, 4096)
        finally:
            srv.stop()
        with open(path, "r", encoding="ascii") as f:
            lines = [ln.strip() for ln in f if ln.strip()]
        if len(lines) < 2:
            raise Fail("write log %r" % lines)
        for ln in lines:
            if int(ln) > 8 or int(ln) < 1:
                raise Fail("write %s" % ln)
    finally:
        os.remove(path)


def early_close(port):
    s = connect(port)
    s.sendall(b"GET /gz/8000 HTTP/1.1\r\nHost: t\r\nAccept-Encoding: gzip\r\n\r\n")
    s.recv(8)
    s.close()
    status, hdrs, got = request(port, "/gz/1000", ae="gzip")
    assert_gzip(status, hdrs, got, 1000)


def gzip_off(binary):
    srv = Srv(binary, [])
    try:
        status, hdrs, got = request(srv.port, "/gz/1000", ae="gzip")
        assert_plain(status, hdrs, got, 1000, vary=False)
        status, hdrs, got = request(srv.port, "/", ae="gzip")
        if got != b"hello\n" or b"content-encoding" in hdrs:
            raise Fail("off hello %r" % got)
    finally:
        srv.stop()


def min_bytes(binary):
    srv = Srv(binary, ["--gzip", "--gzip-min-bytes", "1000"])
    try:
        status, hdrs, got = request(srv.port, "/gz/999", ae="gzip")
        assert_plain(status, hdrs, got, 999, vary=False)
        status, hdrs, got = request(srv.port, "/gz/1000", ae="gzip")
        assert_gzip(status, hdrs, got, 1000)
    finally:
        srv.stop()


def tls_one(binary):
    import ssl

    d = tempfile.mkdtemp(prefix="muro-gz-tls-")
    cert = os.path.join(d, "cert.pem")
    key = os.path.join(d, "key.pem")
    subprocess.run(
        [
            "openssl", "req", "-x509", "-newkey", "ec",
            "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
            "-days", "1", "-subj", "/CN=127.0.0.1",
            "-keyout", key, "-out", cert,
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    srv = Srv(binary, ["--gzip", "--tls-cert", cert, "--tls-key", key])
    try:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        ctx.set_alpn_protocols(["http/1.1"])
        raw = socket.create_connection((HOST, srv.port), timeout=5)
        ss = ctx.wrap_socket(raw, server_hostname="127.0.0.1")
        try:
            ss.sendall(b"GET /gz/1000 HTTP/1.1\r\nHost: t\r\nAccept-Encoding: gzip\r\n\r\n")
            status, hdrs, got, _ = read_response(ss)
        finally:
            ss.close()
        assert_gzip(status, hdrs, got, 1000)
        h2_one(srv.port)
    finally:
        srv.stop()
        os.remove(cert)
        os.remove(key)
        os.rmdir(d)


def h2_one(port):
    try:
        import test_h2_tls as h2
    except Exception as e:
        raise Fail("h2 import %s" % e)
    block = h2.req_block(2, b"/gz/1000") + h2.enc_indexed(16)
    conn = h2.open_h2(port, h2.headers(1, block, end_stream=True))
    try:
        ok = conn.until(lambda: (conn.streams.get(1) or {}).get("end") and (conn.streams.get(1) or {}).get("headers"), 5)
        st = conn.streams.get(1) or {}
        if not ok:
            raise Fail("h2 no response %r" % st)
        if h2.status_of(st) != 200:
            raise Fail("h2 status %s" % h2.status_of(st))
        headers = st.get("headers") or []
        if h2.field(headers, b"content-encoding") != b"gzip":
            raise Fail("h2 encoding %r" % headers)
        if h2.field(headers, b"content-type") != b"application/json":
            raise Fail("h2 type %r" % headers)
        vary = h2.field(headers, b"vary") or b""
        if b"accept-encoding" not in vary.lower() and vary != b"*":
            raise Fail("h2 vary %r" % vary)
        plain = decode_gzip(st.get("data") or b"")
        if plain != original(1000):
            raise Fail("h2 body %d" % len(plain))
    finally:
        conn.s.close()


def run_bin(binary, full):
    name = os.path.basename(binary)

    def wrap(label, fn):
        check("%s %s" % (name, label), fn)

    if full:
        srv = Srv(binary, ["--gzip"])
        try:
            wrap("suite", lambda: suite(srv.port))
            wrap("early-close", lambda: early_close(srv.port))
        finally:
            wrap("stop", srv.stop)
        wrap("write-limit", lambda: write_limit(binary))
        wrap("gzip-off", lambda: gzip_off(binary))
        wrap("min-bytes", lambda: min_bytes(binary))
    else:
        wrap("tls", lambda: tls_one(binary))


def main():
    if len(sys.argv) < 2:
        print("usage: test_gzip.py HELLO_BIN [HELLO_REF_BIN] [HELLO_TLS_BIN]", file=sys.stderr)
        return 2
    bins = sys.argv[1:]
    for i, binary in enumerate(bins):
        tls = binary.endswith("-tls") or i == 2
        run_bin(binary, full=not tls)
    failed = [name for name, ok in results if not ok]
    print("%d passed, %d failed" % (len(results) - len(failed), len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
