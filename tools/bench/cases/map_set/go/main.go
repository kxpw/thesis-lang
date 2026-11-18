package main

import "fmt"

const n int64 = 10000
const keys int64 = 5000

func main() {
	m := make(map[int64]int64, keys)
	s := make(map[int64]struct{}, keys)
	var i int64
	for i = 0; i < n; i++ {
		k := i % keys
		m[k] = i
		s[k] = struct{}{}
	}
	var total int64
	for _, v := range m {
		total += v
	}
	fmt.Println(total + int64(len(m))*1000000 + int64(len(s)))
}
