#!/usr/bin/env python3
"""Verify and cache the pinned TLS archive; requires only Python's standard library."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import urllib.request


def main() -> int:
    """Download atomically after matching the repository lock manifest hash."""
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=root / ".scratch/service-deps/archives")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    manifest = json.loads((root / "third_party/service-tls.lock.json").read_text())
    for provider in manifest["providers"]:
        target = args.cache / Path(provider["url"]).name
        if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == provider["sha256"]:
            print(f"verified cache: {target.name}")
            continue
        request = urllib.request.Request(provider["url"], headers={"User-Agent": "thesis-service-deps/1"})
        with urllib.request.urlopen(request, timeout=60) as response:
            content = response.read()
        if hashlib.sha256(content).hexdigest() != provider["sha256"]:
            raise ValueError(f"SHA-256 mismatch for {target.name}")
        temporary = target.with_name(target.name + ".download")
        temporary.write_bytes(content)
        os.replace(temporary, target)
        print(f"downloaded and verified: {target.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
