package main

import "fmt"

const n int64 = 5000000
const mod int64 = 1000000007

func workload() int64 {
	var acc int64
	var i int64
	for i = 0; i < n; i++ {
		acc = (acc + i*3 + 1) % mod
	}
	return acc
}

func main() {
	fmt.Println(workload())
}
