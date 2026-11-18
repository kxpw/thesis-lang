import io
import re

p = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag\text.ths"
s = io.open(p, encoding="utf-8").read()

start = s.index("fn paste_pairs(lines: List<Text>) -> List<Text>")
end = s.index("fn reverse_chars(line: Text) -> Text")
new_block = '''fn paste_pairs(lines: List<Text>) -> List<Text>
  intent "每两行用制表符拼成一行；奇数行时最后一行原样。"
  example paste_pairs(["a", "b", "c", "d"]) => ["a\\tb", "c\\td"]
  example paste_pairs(["a", "b", "c"]) => ["a\\tb", "c"]
  example paste_pairs([]) => []
  let out: List<Text> = []
  let index = 0
  while index < len(lines)
    out = list_append(out, paste_one(lines, index))
    index = index + 2
  otherwise → out

fn paste_one(lines: List<Text>, index: Int) -> Text
  intent "从 index 起的两个行拼起来；后面没了就只留第一个。"
  example paste_one(["a", "b"], 0) => "a\\tb"
  example paste_one(["a"], 0) => "a"
  otherwise → match list_get(lines, index + 1)
    Option.Some(second) → text_at(lines, index) + "\\t" + second
    Option.None → text_at(lines, index)

'''
s = s[:start] + new_block + s[end:]
io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("rewritten; paste examples:", s.count("example paste_pairs"))
