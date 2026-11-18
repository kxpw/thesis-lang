"""把若干片段拼进一个临时文件，用来单独跑 `thesis test`。"""

import io
import sys

sys.path.insert(0, r"F:\wt\3.5\specs\benchmark\reference\thesis")
from pack_thesis import FRAG_DIR, MAIN_DIR, blocks, decl_of  # noqa: E402

names = sys.argv[1].split(",")
main_name = sys.argv[2]
target = sys.argv[3] if len(sys.argv) > 3 else "_t.ths"

seen = set()
out = []
for name in names:
    path = FRAG_DIR / name
    if not path.is_file():
        continue
    for block in blocks(io.open(path, encoding="utf-8").read()):
        key = decl_of(block)
        if key is not None:
            if key in seen:
                continue
            seen.add(key)
        out.extend(block)
        out.append("")
out.append(io.open(MAIN_DIR / main_name, encoding="utf-8").read())
io.open(FRAG_DIR / target, "w", encoding="utf-8", newline="\n").write("\n".join(out))
print("wrote", target, len(out), "lines")
