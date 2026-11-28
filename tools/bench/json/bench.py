"""Python stdlib worker for the JSON library benchmark."""

import json
import sys
import time
from pathlib import Path

mode, path, count, *flags = sys.argv[1:]
n = int(count)
source = Path(path).read_text(encoding="utf-8")
loads = json.loads


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def batch(count):
    last = None
    good = 0
    if mode == "parse":
        for _ in range(count):
            last = loads(source)
    elif mode == "text":
        for _ in range(count):
            last = encode(value)
    elif mode == "round":
        for _ in range(count):
            original = loads(source)
            good += original == loads(encode(original))
    elif mode == "reject":
        for _ in range(count):
            try:
                loads(source)
            except json.JSONDecodeError:
                good += 1
    else:
        raise ValueError(mode)
    return last, good


if mode == "text":
    value = loads(source)
batch(2)
start = time.perf_counter_ns()
result, passed = batch(n)
elapsed = time.perf_counter_ns() - start
print(elapsed)
if mode == "round":
    assert passed == n
    print("ok")
elif mode == "reject":
    assert passed == n
    print("rejected")
elif flags == ["verify"]:
    print(encode(result) if mode == "parse" else result)
