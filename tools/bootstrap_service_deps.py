#!/usr/bin/env python3
"""Download and SHA-256 verify the fixed service-provider archives for CMake.

Uses the repository lock manifest, never a mutable upstream branch. The default
cache is ignored .scratch/service-deps/archives in this checkout. CMake detects
that cache and still applies its own URL_HASH verification before extraction.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import urllib.request

ROOT = Path(__file__).resolve().parent.parent


def fetch(provider: dict[str, str], directory: Path) -> str:
    """Publish an archive atomically only after verifying its fixed hash."""
    name = Path(provider["url"]).name
    target = directory / name
    expected = provider["sha256"]
    if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == expected:
        return f"verified cache: {name}"
    request = urllib.request.Request(provider["url"], headers={"User-Agent": "thesis-service-deps/1"})
    with urllib.request.urlopen(request, timeout=60) as response:
        content = response.read()
    actual = hashlib.sha256(content).hexdigest()
    if actual != expected:
        raise ValueError(f"SHA-256 mismatch for {name}: expected {expected}, received {actual}")
    temporary = directory / (name + ".download")
    temporary.write_bytes(content)
    os.replace(temporary, target)
    return f"downloaded and verified: {name}"


def main() -> int:
    """Populate the reproducible local archive cache without installing packages."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / ".scratch/service-deps/archives")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    data = json.loads((ROOT / "third_party/service-codecs.lock.json").read_text(encoding="utf-8"))
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        futures = [pool.submit(fetch, provider, args.cache) for provider in data["providers"]]
        for future in futures:
            print(future.result())
    print(f"CMake archive cache: {args.cache.resolve()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
