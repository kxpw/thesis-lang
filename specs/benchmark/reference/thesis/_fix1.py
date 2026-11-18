import io

p = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag\text.ths"
s = io.open(p, encoding="utf-8").read()
old = '''  otherwise → when index + 1 < len(lines)
    → text_at(lines, index) + "\\t" + text_at(lines, index + 1)
    otherwise → text_at(lines, index)'''
new = '''  otherwise → match list_get(lines, index + 1)
    Option.Some(second) → text_at(lines, index) + "\\t" + second
    Option.None → text_at(lines, index)'''
assert old in s, "paste_one body"
s = s.replace(old, new)
io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("patched")
