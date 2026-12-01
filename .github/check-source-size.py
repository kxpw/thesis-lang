"""Keep every compiler source below 1000 lines.

The last four legacy exceptions (`types_call.cpp`, `parser.cpp`, `package.cpp`,
`cli.cpp`) were split during 2026-12-01; the table stays as the mechanism for
pinning a limit should one ever be needed again, but it is empty on purpose:
a new over-budget file fails here rather than being pinned.
"""
from pathlib import Path


LEGACY_LIMITS = {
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
