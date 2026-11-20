#!/usr/bin/env python3
"""Authenticate a real loopback TLS 1.3 service using Python's OpenSSL provider."""
from __future__ import annotations
import argparse
import os
from pathlib import Path
import queue
import socket
import ssl
import subprocess
import threading


def main() -> int:
    """Verify identity, encrypted request/reply, ALPN, and authenticated EOF."""
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server-exe", type=Path, default=root / "cpp/build/bin/tls_engine_tests.exe")
    args = parser.parse_args()
    for truncated in (False, True):
        mode = "--serve-truncated-probe" if truncated else "--serve-probe"
        process = subprocess.Popen([str(args.server_exe.resolve()), mode], cwd=root / "cpp",
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                   encoding="utf-8", errors="replace",
                                   creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        try:
            assert process.stdout is not None
            marker_queue: queue.Queue[str] = queue.Queue()
            threading.Thread(target=lambda: marker_queue.put(process.stdout.readline()), daemon=True).start()
            marker = marker_queue.get(timeout=10).strip()
            if not marker.startswith("TLS_PROBE_PORT "):
                raise AssertionError(f"server did not publish its port: {marker}")
            port = int(marker.split()[1])
            context = ssl.create_default_context(cafile=str(root / "cpp/fixtures/tls/service-ca.pem"))
            context.minimum_version = ssl.TLSVersion.TLSv1_3
            context.maximum_version = ssl.TLSVersion.TLSv1_3
            context.set_alpn_protocols(["http/1.1"])
            with socket.create_connection(("127.0.0.1", port), timeout=10) as transport:
                with context.wrap_socket(transport, server_hostname="localhost", suppress_ragged_eofs=False) as tls:
                    assert tls.version() == "TLSv1.3"
                    assert tls.selected_alpn_protocol() == "http/1.1"
                    tls.sendall(b"hello")
                    result = b""
                    while len(result) < 5:
                        part = tls.recv(5 - len(result))
                        if not part:
                            raise AssertionError("truncated encrypted response")
                        result += part
                    assert result == b"world"
                    if truncated:
                        try:
                            tls.recv(1)
                            raise AssertionError("bare TCP EOF accepted without close_notify")
                        except ssl.SSLEOFError:
                            print("TLS interoperability rejects unauthenticated TCP EOF")
                    else:
                        assert tls.recv(1) == b""
                        print(f"TLS interoperability passed: {ssl.OPENSSL_VERSION}, {tls.version()}, {tls.cipher()[0]}")
            stdout, stderr = process.communicate(timeout=10)
            if process.returncode:
                raise AssertionError(f"server exit={process.returncode}: {stdout}{stderr}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
