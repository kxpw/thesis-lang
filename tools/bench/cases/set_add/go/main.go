package main

import "fmt"

const n int64 = 10000
const keys int64 = 5000

func main() {
	s := make(map[int64]struct{}, keys)
	for i := int64(0); i < n; i++ {
		k := i % keys
		s[k] = struct{}{}
	}
	fmt.Println(len(s))
}
