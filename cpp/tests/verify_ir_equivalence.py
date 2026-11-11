"""Compare raw thesis emit output from two compiler builds for every example.

Usage (from any directory):
  python cpp/tests/verify_ir_equivalence.py --before path/to/old/thesis.exe \
      --after cpp/build/bin/thesis.exe
"""

import argparse
import hashlib
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", required=True, type=Path)
    parser.add_argument("--after", required=True, type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    compilers = [args.before.resolve(), args.after.resolve()]
    examples = sorted((root / "examples").rglob("*.ths"))
    if not examples:
        parser.error("no example files found")
    failures = 0
    for source in examples:
        relative = source.relative_to(root).as_posix()
        results = [subprocess.run([str(exe), "emit", relative], cwd=root,
                                  capture_output=True) for exe in compilers]
        errors = [result for result in results if result.returncode]
        if errors:
            failures += 1
            for result in errors:
                print(f"FAIL {relative}: exit {result.returncode}", file=sys.stderr)
                print(result.stderr.decode("utf-8", "replace"), file=sys.stderr)
        elif results[0].stdout != results[1].stdout:
            failures += 1
            print(f"FAIL {relative}: LLVM IR differs", file=sys.stderr)
        else:
            print(f"OK {relative} {hashlib.sha256(results[1].stdout).hexdigest()}")
    print(f"{len(examples)} files compared, {failures} failures")
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
