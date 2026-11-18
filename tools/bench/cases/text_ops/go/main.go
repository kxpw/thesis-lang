package main

import (
	"fmt"
	"strconv"
	"strings"
)

const n int64 = 20000

func main() {
	var total int64
	var i int64
	for i = 0; i < n; i++ {
		row := "row-" + strconv.FormatInt(i, 10) + ",alpha," + strconv.FormatInt(i*7, 10)
		parts := strings.Split(row, ",")
		joined := strings.Join(parts, "|")
		found := strings.Index(joined, "alpha")
		total += int64(len(joined) + found)
	}
	fmt.Println(total)
}
