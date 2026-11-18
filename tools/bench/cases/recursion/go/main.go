package main

import "fmt"

const rounds int64 = 3
const n int64 = 30

func fib(v int64) int64 {
	if v < 2 {
		return v
	}
	return fib(v-1) + fib(v-2)
}

func main() {
	var total int64
	var i int64
	for i = 0; i < rounds; i++ {
		total += fib(n)
	}
	fmt.Println(total)
}
