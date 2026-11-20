#!/usr/bin/env python3
"""Measure HTTP/1.1 service latency with bounded persistent connections.

This is a closed-loop end-to-end benchmark: each connection sends the next
request after its previous response completes. TLS verification stays enabled.
Connection establishment is measured separately from request latency. The same
command can compare the native service with a compiled thesis handler.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import math
import ssl
import time
from pathlib import Path
from urllib.parse import urlsplit


async def discard_body(reader: asyncio.StreamReader, length: int) -> None:
    """Consume a framed body without retaining the entire response in memory."""
    while length:
        part = await reader.readexactly(min(length, 65536))
        length -= len(part)


async def read_response(
    reader: asyncio.StreamReader, max_body_bytes: int
) -> tuple[int, int, bool]:
    """Read a complete response and reject ambiguous connection boundaries."""
    while True:
        head = await reader.readuntil(b"\r\n\r\n")
        if len(head) > 65536:
            raise ValueError("response headers exceed 64 KiB")
        lines = head[:-4].split(b"\r\n")
        status_line = lines[0].split(b" ", 2)
        if len(status_line) < 2 or status_line[0] not in (b"HTTP/1.0", b"HTTP/1.1"):
            raise ValueError("invalid HTTP status line")
        status = int(status_line[1])
        if status < 100 or status > 599:
            raise ValueError("invalid HTTP status")
        fields: dict[bytes, list[bytes]] = {}
        for line in lines[1:]:
            name, separator, value = line.partition(b":")
            if not separator or not name or name.strip() != name:
                raise ValueError("invalid response header")
            fields.setdefault(name.lower(), []).append(value.strip())
        if status == 101:
            raise ValueError("protocol upgrade is outside this HTTP/1.1 benchmark")
        if 100 <= status < 200:
            continue
        break

    connection_tokens = b",".join(fields.get(b"connection", [])).lower().split(b",")
    close = b"close" in [token.strip() for token in connection_tokens]
    if status_line[0] == b"HTTP/1.0":
        close = b"keep-alive" not in [token.strip() for token in connection_tokens]
    if status in (204, 304):
        return status, 0, close

    transfer = fields.get(b"transfer-encoding", [])
    lengths = fields.get(b"content-length", [])
    if transfer and lengths:
        raise ValueError("response contains both Transfer-Encoding and Content-Length")
    if transfer:
        if b",".join(transfer).lower().strip() != b"chunked":
            raise ValueError("unsupported transfer coding")
        total = 0
        while True:
            chunk_line = await reader.readuntil(b"\r\n")
            if len(chunk_line) > 1024:
                raise ValueError("chunk header exceeds 1 KiB")
            size_text = chunk_line[:-2].split(b";", 1)[0]
            if not size_text or any(c not in b"0123456789abcdefABCDEF" for c in size_text):
                raise ValueError("invalid chunk size")
            size = int(size_text, 16)
            total += size
            if total > max_body_bytes:
                raise ValueError("response body exceeds configured bound")
            if size == 0:
                trailer_bytes = 0
                while True:
                    trailer = await reader.readuntil(b"\r\n")
                    trailer_bytes += len(trailer)
                    if trailer_bytes > 65536:
                        raise ValueError("response trailers exceed 64 KiB")
                    if trailer == b"\r\n":
                        return status, total, close
                    if b":" not in trailer:
                        raise ValueError("invalid response trailer")
            await discard_body(reader, size)
            if await reader.readexactly(2) != b"\r\n":
                raise ValueError("invalid chunk delimiter")
    if lengths:
        values = [piece.strip() for value in lengths for piece in value.split(b",")]
        if not values or any(not value.isdigit() for value in values):
            raise ValueError("invalid Content-Length")
        sizes = [int(value) for value in values]
        if any(size != sizes[0] for size in sizes):
            raise ValueError("conflicting Content-Length")
        size = sizes[0]
        if size > max_body_bytes:
            raise ValueError("response body exceeds configured bound")
        await discard_body(reader, size)
        return status, size, close
    raise ValueError("response has no reusable message boundary")


def percentile(values: list[float], fraction: float) -> float | None:
    """Return the nearest-rank percentile in milliseconds."""
    if not values:
        return None
    ordered = sorted(values)
    return ordered[max(0, math.ceil(len(ordered) * fraction) - 1)] * 1000


async def benchmark(args: argparse.Namespace) -> dict:
    """Run one comparable load point, preserving every failed request count."""
    url = urlsplit(args.url)
    secure = url.scheme == "https"
    port = url.port or (443 if secure else 80)
    context = ssl.create_default_context(
        cafile=str(args.ca_file) if args.ca_file else None
    ) if secure else None
    if context is not None:
        context.set_alpn_protocols(["http/1.1"])
    target = url.path or "/"
    if url.query:
        target += "?" + url.query
    request = (
        f"GET {target} HTTP/1.1\r\nHost: {url.netloc}\r\n"
        "Connection: keep-alive\r\nAccept-Encoding: identity\r\n\r\n"
    ).encode("ascii")
    connections = min(args.connections, args.requests)
    latencies: list[float] = []
    setup_latencies: list[float] = []
    statuses: dict[int, int] = {}
    errors: dict[str, int] = {}
    response_bytes = 0
    failed_requests = 0
    completed_requests = 0
    connected = asyncio.Queue()
    release = asyncio.Event()

    async def run_connection(index: int) -> None:
        nonlocal response_bytes, failed_requests, completed_requests
        count = args.requests // connections + (index < args.requests % connections)
        remaining = count
        writer = None
        announced = False
        try:
            started = time.perf_counter()
            reader, writer = await asyncio.wait_for(
                asyncio.open_connection(
                    url.hostname, port, ssl=context,
                    server_hostname=url.hostname if secure else None,
                    limit=65536,
                ), args.timeout,
            )
            setup_latencies.append(time.perf_counter() - started)
            connected.put_nowait(None)
            announced = True
            await release.wait()
            for _ in range(count):
                started = time.perf_counter()
                writer.write(request)
                async def exchange() -> tuple[int, int, bool]:
                    await writer.drain()
                    return await read_response(reader, args.max_body_bytes)
                status, size, close = await asyncio.wait_for(exchange(), args.timeout)
                latencies.append(time.perf_counter() - started)
                statuses[status] = statuses.get(status, 0) + 1
                response_bytes += size
                completed_requests += 1
                remaining -= 1
                if status != args.expected_status:
                    failed_requests += 1
                if close and remaining:
                    raise ValueError("service closed a connection before its request quota")
        except (OSError, ValueError, asyncio.TimeoutError, asyncio.IncompleteReadError,
                asyncio.LimitOverrunError, ssl.SSLError) as error:
            key = f"{type(error).__name__}: {error}"
            errors[key] = errors.get(key, 0) + 1
            failed_requests += remaining
        finally:
            if not announced:
                connected.put_nowait(None)
            if writer is not None:
                writer.close()
                try:
                    await asyncio.wait_for(writer.wait_closed(), args.timeout)
                except (OSError, asyncio.TimeoutError, ssl.SSLError):
                    pass

    tasks = [asyncio.create_task(run_connection(i)) for i in range(connections)]
    for _ in range(connections):
        await connected.get()
    started = time.perf_counter()
    release.set()
    await asyncio.gather(*tasks)
    elapsed = time.perf_counter() - started
    return {
        "schema_version": 1,
        "url": args.url,
        "workload": "closed-loop HTTP/1.1, one outstanding request per connection",
        "tls": secure,
        "connections_requested": connections,
        "connections_established": len(setup_latencies),
        "requests_requested": args.requests,
        "responses_completed": completed_requests,
        "failed_requests": failed_requests,
        "response_body_bytes": response_bytes,
        "elapsed_seconds": elapsed,
        "responses_per_second": completed_requests / elapsed if elapsed else 0,
        "latency_ms": {"p50": percentile(latencies, .50),
                       "p95": percentile(latencies, .95),
                       "p99": percentile(latencies, .99)},
        "connection_setup_ms": {"p50": percentile(setup_latencies, .50),
                                "p99": percentile(setup_latencies, .99)},
        "statuses": statuses,
        "errors": errors,
    }


def main() -> int:
    """Parse benchmark settings and emit a standalone JSON result."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True)
    parser.add_argument("--connections", type=int, default=16)
    parser.add_argument("--requests", type=int, default=1000)
    parser.add_argument("--timeout", type=float, default=10)
    parser.add_argument("--max-body-bytes", type=int, default=32 * 1024 * 1024)
    parser.add_argument("--expected-status", type=int, default=200)
    parser.add_argument("--ca-file", type=Path, help="Test CA bundle; certificate verification stays enabled")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    try:
        url = urlsplit(args.url)
        port = url.port
        if url.scheme not in ("http", "https") or not url.hostname or url.username is not None:
            raise ValueError("use an http(s) URL without credentials")
        if port is not None and port == 0:
            raise ValueError("the service must have a nonzero port")
        if "\r" in args.url or "\n" in args.url:
            raise ValueError("URL must not contain CR or LF")
        if args.ca_file and url.scheme != "https":
            raise ValueError("--ca-file requires an https URL")
        if min(args.connections, args.requests, args.timeout, args.max_body_bytes) <= 0:
            raise ValueError("connections, requests, timeout and body bound must be positive")
        if not math.isfinite(args.timeout):
            raise ValueError("timeout must be finite")
        if not 100 <= args.expected_status <= 599:
            raise ValueError("expected status must be between 100 and 599")
        result = asyncio.run(benchmark(args))
    except (ValueError, UnicodeError) as error:
        parser.error(str(error))
    text = json.dumps(result, indent=2, ensure_ascii=False) + "\n"
    if args.output:
        args.output.write_text(text, encoding="utf-8")
    print(text, end="")
    return int(result["failed_requests"] != 0)


if __name__ == "__main__":
    raise SystemExit(main())
