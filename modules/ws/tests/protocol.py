#!/usr/bin/env python3
"""Raw RFC 6455 peer. No third-party packages or public services required."""
import base64
import hashlib
import os
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

EXE = str(Path(sys.argv[1]).resolve())
COUNT = 0


def frame(op, data=b"", fin=True):
    first = op | (128 if fin else 0)
    n = len(data)
    header = bytes([first, n]) if n < 126 else bytes([first, 126]) + struct.pack("!H", n) if n < 65536 else bytes([first, 127]) + struct.pack("!Q", n)
    return header + data


def exact(conn, n):
    data = b""
    while len(data) < n:
        more = conn.recv(n - len(data))
        if not more:
            raise EOFError("unexpected EOF")
        data += more
    return data


def incoming(conn):
    a, b = exact(conn, 2)
    assert a & 128, "client fragmented an application send"
    assert b & 128, "client frame was not masked"
    n = b & 127
    if n == 126:
        n = struct.unpack("!H", exact(conn, 2))[0]
    elif n == 127:
        n = struct.unpack("!Q", exact(conn, 8))[0]
    assert n < 2 * 1024 * 1024
    mask = exact(conn, 4)
    data = exact(conn, n)
    return a & 15, bytes(c ^ mask[i % 4] for i, c in enumerate(data))


def close(conn):
    conn.sendall(frame(8, b"\x03\xe8done"))
    op, data = incoming(conn)
    assert op == 8 and data == b"\x03\xe8done", (op, data)


def handshake(conn, malformed=None, coalesced=b"", protocol=False):
    data = b""
    while not data.endswith(b"\r\n\r\n"):
        data += exact(conn, 1)
        assert len(data) < 16384
    lines = data.decode().split("\r\n")
    assert lines[0].startswith("GET /path?x=1 HTTP/1.1")
    headers = dict(line.split(": ", 1) for line in lines[1:] if line)
    assert headers["X-Example"] == "LiteWebRTC"
    assert len(base64.b64decode(headers["Sec-WebSocket-Key"])) == 16
    digest = base64.b64encode(hashlib.sha1((headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
    response = b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: WebSocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: " + digest + b"\r\n"
    if protocol:
        assert headers["Sec-WebSocket-Protocol"] == "sample.v1"
        response += b"Sec-WebSocket-Protocol: sample.v1\r\n"
    if malformed == "accept":
        response = response.replace(digest, b"wrong")
    elif malformed == "extension":
        response += b"Sec-WebSocket-Extensions: permessage-deflate\r\n"
    elif malformed == "duplicate":
        response += b"Sec-WebSocket-Accept: " + digest + b"\r\n"
    elif malformed == "status":
        response = response.replace(b"101 Switching Protocols", b"200 OK")
    elif malformed == "token":
        response = response.replace(b"keep-alive, Upgrade", b"XUpgradeX")
    response += b"\r\n" + coalesced
    for i in range(0, len(response), 3):
        conn.sendall(response[i:i+3])


def case(name, handler, *, mode="", text="-", error=0, expected=None, tls=None, ca="-", host="127.0.0.1"):
    global COUNT
    errors = []
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(8)
    port = listener.getsockname()[1]

    def serve():
        try:
            conn, _ = listener.accept()
            conn.settimeout(5)
            with conn:
                if tls:
                    try:
                        conn = tls.wrap_socket(conn, server_side=True)
                    except ssl.SSLError:
                        if error == 9:
                            return
                        raise
                with conn:
                    handler(conn)
        except Exception as exc:
            errors.append(exc)
        finally:
            listener.close()

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    env = os.environ.copy()
    url = f"{'wss' if tls else 'ws'}://{host}:{port}/path?x=1"
    run = subprocess.run([EXE, url, text, str(ca), mode], capture_output=True, timeout=10, env=env)
    thread.join(6)
    assert not thread.is_alive(), name + " server did not stop"
    assert not errors, (name, errors, run.stderr.decode(errors="replace"))
    assert run.returncode == error, (name, run.returncode, error, run.stderr.decode(errors="replace"))
    assert b"AddressSanitizer" not in run.stderr and b"runtime error:" not in run.stderr, run.stderr
    if expected is not None:
        assert expected in run.stdout, (name, run.stdout, run.stderr)
    COUNT += 1
    print("PASS", name, flush=True)


def echo(conn):
    handshake(conn)
    assert incoming(conn) == (1, b"hello")
    conn.sendall(frame(1, b"hello"))
    close(conn)


def fragmented(conn):
    handshake(conn, coalesced=frame(2, b"a", False))
    conn.sendall(frame(9, b"mid-fragment"))
    assert incoming(conn) == (10, b"mid-fragment")
    data = frame(0, b"b", False) + frame(0, b"c") + frame(1, b"")
    for b in data:
        conn.sendall(bytes([b]))
    close(conn)


def large(conn):
    handshake(conn)
    data = bytes(i % 251 for i in range(70000))
    conn.sendall(frame(2, data))
    close(conn)


def ping(conn):
    handshake(conn)
    assert incoming(conn) == (9, b"hello")
    conn.sendall(frame(10, b"hello"))
    close(conn)


def queue(conn):
    handshake(conn)
    op, data = incoming(conn)
    assert op == 2 and len(data) == 160
    close(conn)


def client_close(conn):
    handshake(conn)
    assert incoming(conn) == (8, b"\x03\xe8done")
    conn.sendall(frame(8, b"\x03\xe8done"))


def timeout(conn):
    time.sleep(0.3)


def idle(conn):
    handshake(conn)
    time.sleep(0.3)


def close_timeout(conn):
    handshake(conn)
    assert incoming(conn)[0] == 8
    time.sleep(0.7)


def bad(payload, mode=""):
    def run(conn):
        handshake(conn)
        conn.sendall(payload)
        # Error closure may be abrupt; no success Close is required here.
        while conn.recv(1024):
            pass
    return run


def bad_http(kind):
    def run(conn):
        try:
            handshake(conn, malformed=kind)
        except (BrokenPipeError, ConnectionResetError):
            pass
    return run


def main():
    case("text echo and client masking", echo, text="hello", expected=b"message 1 5 68656c6c6f")
    case("TCP split headers + fragmented binary + interleaved Ping + empty text", fragmented,
         expected=b"message 2 3 616263")
    case("64-bit length fragmented TCP reads", large, expected=b"message 2 70000 ")
    case("Ping/Pong", ping, mode="ping")
    case("atomic bounded send/backpressure", queue, mode="backpressure")
    case("client initiated Close", client_close, mode="close")
    case("upgrade timeout", timeout, mode="timeout", error=6)
    case("idle timeout", idle, mode="timeout", error=6)
    case("close timeout", close_timeout, mode="close", error=6)
    case("subprotocol", lambda conn: (handshake(conn, protocol=True), close(conn)), mode="protocol")
    for label, payload in [
        ("masked server", b"\x82\x80\x00\x00\x00\x00"),
        ("reserved bits", b"\xc2\x00"), ("reserved opcode", b"\x83\x00"),
        ("continuation without start", b"\x80\x00"),
        ("control fragmentation", b"\x09\x00"),
        ("nonminimal length", b"\x82\x7e\x00\x01x"),
        ("invalid UTF8", frame(1, b"\xc0\x80")),
        ("invalid Close length", frame(8, b"\x01")),
        ("invalid Close code", frame(8, b"\x03\xed")),
        ("interrupted fragment", frame(1, b"a", False) + frame(1, b"b")),
        ("invalid 64-bit length", b"\x82\x7f\x80" + b"\x00" * 7),
    ]:
        case(label, bad(payload), error=5)
    case("bounded receive", bad(frame(2, b"x" * 65)), mode="small", error=8)
    case("fragment cumulative bound", bad(frame(2, b"x" * 40, False) + frame(0, b"x" * 40)), mode="small", error=8)
    for kind in ["accept", "extension", "duplicate", "status", "token"]:
        case("reject HTTP " + kind, bad_http(kind), error=5)
    case("EOF without WS Close", lambda conn: handshake(conn), error=10)

    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        cert, key = path / "cert.pem", path / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                        "-nodes", "-keyout", str(key), "-out", str(cert), "-days", "1", "-subj", "/CN=localhost",
                        "-addext", "subjectAltName=DNS:localhost"], check=True, capture_output=True)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(cert, key)
        case("WSS trusted CA + hostname", echo, tls=context, ca=cert, host="localhost", text="hello")
        case("WSS rejects hostname mismatch", lambda conn: None, tls=context, ca=cert, error=9)
        case("WSS rejects untrusted certificate", lambda conn: None, tls=context, host="localhost", error=9)
        names = []
        def select_sni(sock, name, original):
            names.append(name)
            if name != "localhost":
                return ssl.ALERT_DESCRIPTION_UNRECOGNIZED_NAME
        context.set_servername_callback(select_sni)
        case("WSS sends SNI before Upgrade", echo, tls=context, ca=cert, host="localhost", text="hello")
        assert names == ["localhost"], names

        # Public WSS chains commonly use SHA-384-signed intermediates even when
        # the leaf is P256/SHA256. A self-signed leaf alone cannot test that.
        ca_key, ca_cert = path / "ca.key", path / "ca.pem"
        request = path / "leaf.csr"
        extensions = path / "leaf.ext"
        extensions.write_text("subjectAltName=DNS:localhost\nbasicConstraints=critical,CA:FALSE\n"
                              "keyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\n")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-384",
                        "-sha384", "-nodes", "-keyout", str(ca_key), "-out", str(ca_cert),
                        "-days", "1", "-subj", "/CN=Lite test root", "-addext", "basicConstraints=critical,CA:TRUE",
                        "-addext", "keyUsage=critical,keyCertSign,cRLSign"], check=True, capture_output=True)
        subprocess.run(["openssl", "req", "-new", "-key", str(key), "-out", str(request),
                        "-subj", "/CN=localhost"], check=True, capture_output=True)
        signed = path / "signed.pem"
        subprocess.run(["openssl", "x509", "-req", "-in", str(request), "-CA", str(ca_cert),
                        "-CAkey", str(ca_key), "-CAcreateserial", "-sha384", "-days", "1", "-out", str(signed),
                        "-extfile", str(extensions)], check=True, capture_output=True)
        chain_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        chain_context.minimum_version = chain_context.maximum_version = ssl.TLSVersion.TLSv1_2
        chain_context.load_cert_chain(signed, key)
        chain_context.set_servername_callback(select_sni)
        case("WSS SHA384-signed certificate chain", echo, tls=chain_context, ca=ca_cert, host="localhost", text="hello")
    print(f"PASS {COUNT} independent protocol scenarios")


if __name__ == "__main__":
    main()
