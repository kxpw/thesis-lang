"""Keep new compiler sources below 1000 lines; do not grow existing exceptions.

The four legacy files are over the budget. Their limits are pinned to the
current size so this gate still catches new growth; splitting them is tracked
separately from feature work.
"""
from pathlib import Path


LEGACY_LIMITS = {
    "cli.cpp": 2948,
    "package.cpp": 1093,
    "parser.cpp": 1512,
    "types_call.cpp": 1454,
}

root = Path(__file__).resolve().parents[1] / "cpp" / "src" / "thesis"
failed = False
for source in sorted(root.iterdir()):
    if not source.is_file() or source.suffix not in {".cpp", ".h"}:
        continue
    with source.open(encoding="utf-8") as stream:
        count = sum(1 for _ in stream)
    limit = LEGACY_LIMITS.get(source.name, 1000)
    if count > limit:
        print(f"{source.relative_to(root.parents[2])}: {count} lines (limit: {limit})")
        failed = True
raise SystemExit(int(failed))
