import io

p = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag\text.ths"
s = io.open(p, encoding="utf-8").read()

start = s.index("fn paste_pairs(")
end = s.index("fn reverse_chars(line: Text) -> Text")
new_block = (
    'fn paste_pairs(lines: List<Text>) -> List<Text>\n'
    '  intent "每两行用制表符拼成一行；奇数行时最后一行原样。"\n'
    '  example paste_pairs(["a", "b", "c", "d"]) => ["a\\tb", "c\\td"]\n'
    '  example paste_pairs(["a", "b", "c"]) => ["a\\tb", "c"]\n'
    '  example paste_pairs([]) => []\n'
    '  let out: List<Text> = []\n'
    '  let index = 0\n'
    '  while index < len(lines)\n'
    '    out = list_append(out, paste_one(lines, index))\n'
    '    index = index + 2\n'
    '  otherwise → out\n'
    '\n'
    'fn paste_one(lines: List<Text>, index: Int) -> Text\n'
    '  intent "从 index 起的两个行拼起来；后面没了就只留第一个。"\n'
    '  example paste_one(["a", "b"], 0) => "a\\tb"\n'
    '  example paste_one(["a"], 0) => "a"\n'
    '  otherwise → match list_get(lines, index + 1)\n'
    '    Option.Some(second) → text_at(lines, index) + "\\t" + second\n'
    '    Option.None → text_at(lines, index)\n'
    '\n'
)
s = s[:start] + new_block + s[end:]
io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("ok; examples:", s.count("example paste_pairs"), "| items left:", s.count("items"))
