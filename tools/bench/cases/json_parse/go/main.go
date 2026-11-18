package main

import (
	"fmt"
	"os"
)

// 与 thesis / Python 版本同一个算法：按字节扫描一个平铺的 JSON 数组，
// 数字累加数值，字符串累加解码后的长度。只覆盖本基准生成的子集
// （整数与带 \" 转义的字符串）。

func byteOr(src []byte, at int) int64 {
	if at < 0 || at >= len(src) {
		return -1
	}
	return int64(src[at])
}

func isDigit(b int64) bool { return b >= 48 && b <= 57 }

func isSpace(b int64) bool { return b == 32 || b == 10 || b == 13 || b == 9 }

func skipSpace(src []byte, at int) int {
	for isSpace(byteOr(src, at)) {
		at++
	}
	return at
}

func parseNumber(src []byte, at int) (int64, int) {
	negative := byteOr(src, at) == 45
	i := at
	if negative {
		i++
	}
	var value int64
	for isDigit(byteOr(src, i)) {
		value = value*10 + byteOr(src, i) - 48
		i++
	}
	if negative {
		value = -value
	}
	return value, i
}

func parseString(src []byte, at int) (int64, int) {
	i := at + 1
	var length int64
	done := false
	for !done {
		b := byteOr(src, i)
		if b != 34 {
			length++
		}
		done = b == 34
		if b == 92 {
			i += 2
		} else {
			i++
		}
	}
	return length, i
}

func parseValue(src []byte, at int) (int64, int) {
	i := skipSpace(src, at)
	if byteOr(src, i) == 34 {
		return parseString(src, i)
	}
	return parseNumber(src, i)
}

func parseArray(src []byte, at int) (int64, int) {
	i := skipSpace(src, at+1)
	var total int64
	more := true
	for more {
		value, next := parseValue(src, i)
		total += value
		j := skipSpace(src, next)
		b := byteOr(src, j)
		more = b == 44
		if b == 44 {
			i = j + 1
		} else {
			i = j
		}
	}
	return total, i + 1
}

func main() {
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	total, _ := parseArray(data, 0)
	fmt.Println(total)
}
