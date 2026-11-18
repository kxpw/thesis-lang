package main

import "fmt"

const n = 1000000

func main() {
	xs := make([]int64, 0, n)
	var i int64
	for i = 0; i < n; i++ {
		xs = append(xs, i*7)
	}
	var total int64
	for _, x := range xs {
		total += x
	}
	fmt.Println(total + int64(len(xs)))
}
