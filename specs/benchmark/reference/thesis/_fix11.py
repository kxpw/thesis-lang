import io

p = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag\text.ths"
s = io.open(p, encoding="utf-8").read()

# `when count < 1 → []` 这种「分支体的值是空列表字面量」会让解析器报
# 「括号没有关上」。改成一个有类型的空列表绑定 —— 顺便也更符合本语言
# 「所有 let 都在分支之前」的读写习惯。
s = s.replace(
    '  example take_first(["a"], 0) => []\n  when count < 1 → []\n  otherwise → list_slice(lines, 0, count)',
    '  example take_first(["a"], 0) => []\n  let empty: List<Text> = []\n  when count < 1 → empty\n  otherwise → list_slice(lines, 0, count)',
)
s = s.replace(
    '  example take_last(["a"], -1) => []\n  when count < 1 → []\n  otherwise → list_slice(lines, len(lines) - count, len(lines))',
    '  example take_last(["a"], -1) => []\n  let empty: List<Text> = []\n  when count < 1 → empty\n  otherwise → list_slice(lines, len(lines) - count, len(lines))',
)
io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("patched:", s.count("let empty: List<Text> = []"))
