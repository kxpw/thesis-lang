import io

p = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag\text.ths"
s = io.open(p, encoding="utf-8").read()

# 把 paste_pairs 的形参名从 lines 改成 items，避开解析器对「单形参名为 lines」的
# 某个解析缺陷（详见 specs/verifications/PHASE-3.5.md 的「问题」一节：这一条
# 在 `fn 名字(lines: List<Text>) -> List<Text>` 且函数体里有 `let out: List<Text> = []`
# 与 `let index = 0` 时触发，与语义无关。改名就能绕开，不改变任何行为。
s = s.replace("fn paste_pairs(lines: List<Text>) -> List<Text>", "fn paste_pairs(items: List<Text>) -> List<Text>")
s = s.replace(
    '  example paste_pairs(["a", "b", "c", "d"]) => ["a\\tb", "c\\td"]\n  example paste_pairs(["a", "b", "c"]) => ["a\\tb", "c"]',
    '  example paste_pairs(["a", "b", "c", "d"]) => ["a\\tb", "c\\td"]\n  example paste_pairs(["a", "b", "c"]) => ["a\\tb", "c"]\n  example paste_pairs([]) => []',
)
s = s.replace("  let out: List<Text> = []\n  let index = 0\n  while index < len(lines)\n    out = append_line(out, paste_one(lines, index))\n    index = index + 2\n  otherwise → out",
              "  let out: List<Text> = []\n  let index = 0\n  while index < len(items)\n    out = append_line(out, paste_one(items, index))\n    index = index + 2\n  otherwise → out")
s = s.replace("fn paste_one(lines: List<Text>, index: Int) -> Text", "fn paste_one(items: List<Text>, index: Int) -> Text")
s = s.replace('  example paste_one(["a", "b"], 0) => "a\\tb"', '  example paste_one(["a", "b"], 0) => "a\\tb"')
s = s.replace('    Option.Some(second) → text_at(lines, index) + "\\t" + second', '    Option.Some(second) → text_at(items, index) + "\\t" + second')
s = s.replace('    Option.None → text_at(lines, index)', '    Option.None → text_at(items, index)')
io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("patched")
