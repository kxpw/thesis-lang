"""Verify compiled TLS HTTP handlers with Python/OpenSSL strict authenticated EOF."""
import os
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import tempfile
import time


def run_service(executable, with_fs):
    fixtures = Path(__file__).resolve().parent.parent / "fixtures/tls"
    with socket.socket() as reserved:
        reserved.bind(("127.0.0.1", 0))
        port = reserved.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="thesis-https-") as directory:
        payload = Path(directory) / "payload.txt"
        payload.write_text("TLS explicit Fs", encoding="utf-8")
        extra = f'''fn file_reply(store: Fs, request: HttpRequest) -> HttpReply
  intent "Filesystem access is explicit inside a TLS business handler."
  otherwise → match fs_read(store, "{payload.as_posix()}")
    Result.Ok(content) → HttpReply.HttpReply(200, ["X-Test: a", "X-Test: b"], text_bytes(content))
    Result.Err(_) → HttpReply.HttpReply(404, [], text_bytes("missing"))
''' if with_fs else ""
        call = (f'http_serve_tls_with_fs(net, disk, certificate, key, "127.0.0.1", {port}, 1, '
                '|store: Fs, request: HttpRequest| → file_reply(store, request))') if with_fs else (
                f'http_serve_tls(net, certificate, key, "127.0.0.1", {port}, 1, '
                '|request: HttpRequest| → HttpReply.HttpReply(200, ["X-Test: a", "X-Test: b"], text_bytes("ok\\n")))')
        source = extra + f'''fn credential(disk: Fs, path: Text) -> Bytes
  intent "Load PEM through the explicit Fs capability."
  otherwise → match fs_read(disk, path)
    Result.Ok(value) → text_bytes(value)
    Result.Err(_) → text_bytes("")
fn main(net: Net, disk: Fs, out: Console) -> Unit
  intent "The runtime owns TLS and sockets while thesis owns business behavior."
  let certificate = credential(disk, "{(fixtures / 'service-cert.pem').as_posix()}")
  let key = credential(disk, "{(fixtures / 'service-key.pem').as_posix()}")
  let result = {call}
  otherwise → match result
    Result.Ok(n) → println(out, text_from_int(n))
    Result.Err(_) → println(out, "error")
'''
        path = Path(directory) / "service.ths"
        path.write_text(source, encoding="utf-8")
        process = subprocess.Popen([executable, "run", str(path)], stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        try:
            connection = None
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                try:
                    connection = socket.create_connection(("127.0.0.1", port), timeout=0.2)
                    break
                except OSError:
                    if process.poll() is not None:
                        break
                    time.sleep(0.02)
            if connection is None:
                stdout, stderr = process.communicate(timeout=2)
                raise AssertionError((stdout, stderr))
            context = ssl.create_default_context(cafile=str(fixtures / "service-ca.pem"))
            context.minimum_version = ssl.TLSVersion.TLSv1_2
            context.set_alpn_protocols(["http/1.1"])
            # The connect loop above uses a 0.2 s timeout for fast retries; the
            # TLS handshake needs a normal budget or slow CI machines fail it.
            connection.settimeout(10)
            with context.wrap_socket(connection, server_hostname="localhost", suppress_ragged_eofs=False) as secured:
                secured.settimeout(6)
                assert secured.selected_alpn_protocol() == "http/1.1"
                secured.sendall(b"GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n")
                wire = bytearray()
                while True:
                    chunk = secured.recv(4096)
                    if not chunk:
                        break  # Missing close_notify raises SSLEOFError instead.
                    wire.extend(chunk)
            stdout, stderr = process.communicate(timeout=8)
            assert process.returncode == 0 and stdout.strip().splitlines()[-1] == b"1", (stdout, stderr)
            head, body = bytes(wire).split(b"\r\n\r\n", 1)
            assert head.startswith(b"HTTP/1.1 200 ") and head.count(b"X-Test:") == 2, head
            assert body == (b"TLS explicit Fs" if with_fs else b"ok\n"), body
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=5)


if __name__ == "__main__":
    executable = str(Path(sys.argv[1]).resolve())
    run_service(executable, False)
    run_service(executable, True)
    print("compiled TLS HTTP: verified certificates, ALPN, explicit Fs and authenticated close_notify passed")
