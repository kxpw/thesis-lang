package main

import (
	"fmt"
	"maps"
	"time"
)

const n = 16384
const r = 16

// Force each constructor to produce a real map without forcing it to escape.
//
//go:noinline
func constructedSize(m map[int]int) int64 {
	return int64(len(m))
}

func populated() map[int]int {
	m := make(map[int]int)
	for i := 0; i < n; i++ {
		m[i] = i + 1
	}
	return m
}

func report(name string, elapsed time.Duration, checksum int64) {
	fmt.Println(name, elapsed.Nanoseconds(), checksum)
}

func main() {
	var sum int64
	start := time.Now()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			sum += constructedSize(make(map[int]int))
		}
	}
	report("new_empty", time.Since(start), sum)

	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			sum += constructedSize(map[int]int{i: i + 1})
		}
	}
	report("new_single", time.Since(start), sum)

	sum = 0
	var elapsed time.Duration
	for pass := 0; pass < r; pass++ {
		start = time.Now()
		m := populated()
		elapsed += time.Since(start)
		sum += int64(len(m))
	}
	report("insert", elapsed, sum)

	m := populated()
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			m[i] = i + 2
		}
	}
	elapsed = time.Since(start)
	sum = 0
	for _, v := range m {
		sum += int64(v)
	}
	report("overwrite", elapsed, sum)

	m = populated()
	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			sum += int64(m[i])
		}
	}
	report("get_hit", time.Since(start), sum)

	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := n; i < 2*n; i++ {
			if _, ok := m[i]; !ok {
				sum++
			}
		}
	}
	report("get_miss", time.Since(start), sum)

	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			if _, ok := m[i]; ok {
				sum++
			}
		}
	}
	report("has_hit", time.Since(start), sum)

	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := n; i < 2*n; i++ {
			if _, ok := m[i]; !ok {
				sum++
			}
		}
	}
	report("has_miss", time.Since(start), sum)

	sum = 0
	elapsed = 0
	for pass := 0; pass < r; pass++ {
		removing := populated()
		start = time.Now()
		for i := 0; i < n; i++ {
			delete(removing, i)
		}
		elapsed += time.Since(start)
		sum += int64(len(removing))
	}
	report("remove_hit", elapsed, sum)

	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for i := n; i < 2*n; i++ {
			delete(m, i)
		}
	}
	elapsed = time.Since(start)
	report("remove_miss", elapsed, int64(len(m)))

	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		for _, v := range m {
			sum += int64(v)
		}
	}
	report("iter", time.Since(start), sum)

	sum = 0
	elapsed = 0
	for pass := 0; pass < r; pass++ {
		start = time.Now()
		items := make([]int, 0, len(m))
		for k := range m {
			items = append(items, k)
		}
		elapsed += time.Since(start)
		for _, k := range items {
			sum += int64(k)
		}
	}
	report("keys", elapsed, sum)

	sum = 0
	elapsed = 0
	for pass := 0; pass < r; pass++ {
		start = time.Now()
		items := make([]int, 0, len(m))
		for _, v := range m {
			items = append(items, v)
		}
		elapsed += time.Since(start)
		for _, v := range items {
			sum += int64(v)
		}
	}
	report("values", elapsed, sum)

	left, right := populated(), populated()
	sum = 0
	start = time.Now()
	for pass := 0; pass < r; pass++ {
		if maps.Equal(left, right) {
			sum++
		}
	}
	report("equal", time.Since(start), sum)
}
