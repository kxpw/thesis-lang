import sys


# 与 thesis / Go 版本同一个算法：按字节扫描一个平铺的 JSON 数组，
# 数字累加数值，字符串累加解码后的长度。只覆盖本基准生成的子集
# （整数与带 \" 转义的字符串）。

def byte_or(src, at):
    if at < 0 or at >= len(src):
        return -1
    return src[at]


def is_digit(b):
    return 48 <= b <= 57


def is_space(b):
    return b in (32, 10, 13, 9)


def skip_space(src, at):
    while is_space(byte_or(src, at)):
        at += 1
    return at


def parse_number(src, at):
    negative = byte_or(src, at) == 45
    i = at + 1 if negative else at
    value = 0
    while is_digit(byte_or(src, i)):
        value = value * 10 + byte_or(src, i) - 48
        i += 1
    return (-value if negative else value), i


def parse_string(src, at):
    i = at + 1
    length = 0
    done = False
    while not done:
        b = byte_or(src, i)
        if b != 34:
            length += 1
        done = b == 34
        i = i + 2 if b == 92 else i + 1
    return length, i


def parse_value(src, at):
    i = skip_space(src, at)
    if byte_or(src, i) == 34:
        return parse_string(src, i)
    return parse_number(src, i)


def parse_array(src, at):
    i = skip_space(src, at + 1)
    total = 0
    more = True
    while more:
        value, nxt = parse_value(src, i)
        total += value
        j = skip_space(src, nxt)
        b = byte_or(src, j)
        more = b == 44
        i = j + 1 if b == 44 else j
    return total


with open(sys.argv[1], "rb") as f:
    data = f.read()
print(parse_array(data, 0))
