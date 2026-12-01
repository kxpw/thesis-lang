"""Run compiled thesis handlers on real sockets, with bounded process teardown."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

CRLF = b"\r\n"


def run_service(executable, status, body, expected_status, expected_body, with_fs=False, with_module=False):
    with socket.socket() as reserved:
        reserved.bind(("127.0.0.1", 0))
        port = reserved.getsockname()[1]
    source = f'''fn main(net: Net, out: Console) -> Unit
  intent "Serve exactly one real request and release its captured value."
  let captured = "captured value"
  let result = http_serve(net, "127.0.0.1", {port}, 1, |request: HttpRequest| → HttpReply.HttpReply({status}, ["X-Test: a", "X-Test: b", "X-Capture: {{captured}}"], {body}))
  otherwise -> match result
    Result.Ok(n) -> println(out, text_from_int(n))
    Result.Err(_) -> println(out, "error")
'''
    with tempfile.TemporaryDirectory(prefix="thesis-http-process-") as directory:
        if with_module:
            module = Path(directory) / "handler_factory.ths"
            module.write_text('''pub fn make_handler(greeting: Text) -> Fn<HttpRequest> -> HttpReply
  intent "The library owns its protocol DTO identities and captured value."
  otherwise → |request: HttpRequest| → HttpReply.HttpReply(200, ["X-Test: a", "X-Test: b", "X-Capture: {greeting}"], bytes_slice(text_bytes("你"), 0, 1))
''', encoding="utf-8")
            source = f'''import handler_factory as handlers
fn main(net: Net, out: Console) -> Unit
  intent "Run an imported handler on real sockets without caller DTO identity coercion."
  let result = http_serve(net, "127.0.0.1", {port}, 1, handlers.make_handler("captured value"))
  otherwise → match result
    Result.Ok(n) → println(out, text_from_int(n))
    Result.Err(_) → println(out, "error")
'''
        if with_fs:
            value = Path(directory) / "value.txt"
            value.write_text("from explicit Fs", encoding="utf-8")
            source = f'''fn file_reply(store: Fs, request: HttpRequest, captured: Text) -> HttpReply
  intent "Read a file using the explicit capability, outside socket ownership."
  otherwise → match fs_read(store, "{value.as_posix()}")
    Result.Ok(content) → HttpReply.HttpReply(200, ["X-Test: a", "X-Test: b", "X-Capture: {{captured}}"], text_bytes(content))
    Result.Err(_) → HttpReply.HttpReply(404, [], text_bytes("missing"))
fn main(net: Net, disk: Fs, out: Console) -> Unit
  intent "Inject Fs into a scoped callback, never capture its authority."
  let captured = "captured value"
  let result = http_serve_with_fs(net, disk, "127.0.0.1", {port}, 1, |store: Fs, request: HttpRequest| → file_reply(store, request, captured))
  otherwise → match result
    Result.Ok(n) → println(out, text_from_int(n))
    Result.Err(_) → println(out, "error")
'''
        path = Path(directory) / "server.ths"
        path.write_text(source, encoding="utf-8")
        env = os.environ.copy()
        env["THESIS_WORKERS"] = "2"
        process = subprocess.Popen(
            [executable, "run", str(path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        try:
            deadline = time.monotonic() + 15
            connection = None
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
                raise AssertionError(f"service did not start: {stdout!r} {stderr!r}")
            with connection:
                connection.settimeout(6)
                connection.sendall(b"GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n")
                wire = bytearray()
                while True:
                    chunk = connection.recv(4096)
                    if not chunk:
                        break
                    wire.extend(chunk)
            stdout, stderr = process.communicate(timeout=8)
            assert process.returncode == 0, stderr.decode(errors="replace")
            assert stdout.strip().splitlines()[-1] == b"1", (stdout, stderr)
            head, response_body = bytes(wire).split(b"\r\n\r\n", 1)
            assert int(head.split(b" ")[1]) == expected_status, head
            assert response_body == expected_body, response_body
            if expected_status == 200:
                assert head.count(b"X-Test:") == 2, head
                assert b"captured value" in head, head
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=5)


def run_trap_isolation(executable):
    """A trap in one request answers 500; the service keeps serving."""
    with socket.socket() as reserved:
        reserved.bind(("127.0.0.1", 0))
        port = reserved.getsockname()[1]
    body_ok = chr(34) + "ok" + chr(34)
    source = (
        "fn route(request: HttpRequest) -> HttpReply\n"
        "  intent \"Target /boom divides by zero at runtime; others answer ok.\"\n"
        "  when request.target == \"/boom\" \u2192 HttpReply.HttpReply(200, [], text_bytes(text_from_int(1 / (text_len(request.target) - 5))))\n"
        "  otherwise \u2192 HttpReply.HttpReply(200, [], text_bytes(" + body_ok + "))\n"
        "\n"
        "fn main(net: Net, out: Console) -> Unit\n"
        "  intent \"Two requests: the first traps, the second is served normally.\"\n"
        "  let result = http_serve(net, \"127.0.0.1\", " + str(port) + ", 2, |request: HttpRequest| \u2192 route(request))\n"
        "  otherwise \u2192 match result\n"
        "    Result.Ok(n) \u2192 println(out, text_from_int(n))\n"
        "    Result.Err(_) \u2192 println(out, \"error\")\n"
    )
    with tempfile.TemporaryDirectory(prefix="thesis-http-trap-") as directory:
        path = Path(directory) / "server.ths"
        path.write_text(source, encoding="utf-8")
        env = os.environ.copy()
        env["THESIS_WORKERS"] = "2"
        process = subprocess.Popen(
            [executable, "run", str(path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        try:
            deadline = time.monotonic() + 15
            connection = None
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
                raise AssertionError(f"service did not start: {stdout!r} {stderr!r}")

            def request(sock, target):
                sock.sendall(b"GET " + target.encode() + b" HTTP/1.1" + CRLF + b"Host: localhost" + CRLF + CRLF)
                wire = bytearray()
                while True:
                    chunk = sock.recv(4096)
                    if not chunk:
                        break
                    wire.extend(chunk)
                    if CRLF + CRLF in wire:
                        head, _, body = bytes(wire).partition(CRLF + CRLF)
                        length = 0
                        for line in head.split(CRLF):
                            if line.lower().startswith(b"content-length:"):
                                length = int(line.split(b":")[1])
                        if len(body) >= length:
                            break
                head, _, body = bytes(wire).partition(CRLF + CRLF)
                return int(head.split(b" ")[1]), body

            with connection:
                connection.settimeout(6)
                trapped_status, trapped_body = request(connection, "/boom")
            with socket.create_connection(("127.0.0.1", port), timeout=6) as second:
                second.settimeout(6)
                healthy_status, healthy_body = request(second, "/ok")

            stdout, stderr = process.communicate(timeout=10)
            assert process.returncode == 0, stderr.decode(errors="replace")
            assert stdout.strip().splitlines()[-1] == b"2", (stdout, stderr)
            assert trapped_status == 500 and trapped_body == b"500" + b"\n", (trapped_status, trapped_body)
            assert healthy_status == 200 and healthy_body == b"ok", (healthy_status, healthy_body)
            assert "\u8bf7\u6c42\u88ab\u9694\u79bb" in stderr.decode(errors="replace"), stderr
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=5)

if __name__ == "__main__":
    exe = str(Path(sys.argv[1]).resolve())
    run_service(exe, 200, 'bytes_slice(text_bytes("你"), 0, 1)', 200, bytes([228]))
    run_service(exe, 4294967496, 'text_bytes("bad")', 500, b"500\n")
    run_service(exe, 200, '', 200, b"from explicit Fs", with_fs=True)
    run_service(exe, 200, '', 200, bytes([228]), with_module=True)
    run_trap_isolation(exe)
    print("compiled HTTP service: binary body, captures, duplicate headers, status checks and per-request trap isolation passed")
