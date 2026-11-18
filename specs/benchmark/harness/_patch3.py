import io

path = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(path, encoding="utf-8").read()
old = '''if __name__ == "__main__" and not __debug__:
    pass

'''
assert old in src
src = src.replace(old, "")
io.open(path, "w", encoding="utf-8", newline="\n").write(src)
print("removed debug block")
