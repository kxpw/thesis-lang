package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"
)

// 与 thesis / Python 版本同一个算法：按 \n 切行、按 , 切列，
// 第 0 列与第 2 列解析成整数后聚合。

func main() {
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	lines := strings.Split(string(data), "\n")
	var total int64
	var count int64
	var peak int64
	for _, line := range lines {
		parts := strings.Split(line, ",")
		id, _ := strconv.ParseInt(parts[0], 10, 64)
		value, _ := strconv.ParseInt(parts[2], 10, 64)
		total += id + value
		count++
		if value > peak {
			peak = value
		}
	}
	fmt.Println(total + count*1000000 + peak)
}
