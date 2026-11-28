package main

import "slices"

const (
	n       = 16384
	r       = 16
	m       = 16
	lookups = 32768
)

func sumInts(xs []int64) int64 {
	var total int64
	for _, x := range xs {
		total += x
	}
	return total
}

func orderSum(xs []int64) int64 {
	var total int64
	for i, x := range xs {
		total += int64(i%7) * x
	}
	return total
}

func sequential(n int) []int64 {
	xs := make([]int64, 0, n)
	for i := 0; i < n; i++ {
		xs = append(xs, int64(i))
	}
	return xs
}

// N Ints in [0, n) whose ascending order is not their index order.
func unsorted(n int) []int64 {
	xs := make([]int64, n)
	state := int64(12345)
	for i := range xs {
		state = (state*1103515245 + 12345) % 2147483648
		xs[i] = state % int64(n)
	}
	return xs
}

func key(x int64) int64 { return x % 97 }

func runAppend() {
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		xs := sequential(n)
		finish(start, 0)
		total += sumInts(xs)
	}
	report("list_append", 0, total)
}

func runGet() {
	xs := sequential(n)
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < n; i++ {
			if i < len(xs) {
				total += xs[i]
			} else {
				total += -999999
			}
		}
	}
	finish(start, 1)
	report("list_get", 1, total)
}

func runSet() {
	xs := sequential(n)
	for pass := 0; pass < r; pass++ {
		start := tick()
		for i := 0; i < n; i++ {
			xs[i] = int64(i) + 1
		}
		finish(start, 2)
	}
	report("list_set", 2, sumInts(xs))
}

func runSlice() {
	xs := sequential(n)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		part := append([]int64(nil), xs[n/4:(3*n)/4]...)
		finish(start, 3)
		total += sumInts(part)
	}
	report("list_slice", 3, total)
}

func runConcat() {
	xs := sequential(n)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		both := make([]int64, 0, 2*n)
		both = append(both, xs...)
		both = append(both, xs...)
		finish(start, 4)
		total += sumInts(both)
	}
	report("list_concat", 4, total)
}

func runReverse() {
	xs := sequential(n)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		back := make([]int64, n)
		for i, x := range xs {
			back[n-1-i] = x
		}
		finish(start, 5)
		total += orderSum(back)
	}
	report("list_reverse", 5, total)
}

func runSort() {
	xs := unsorted(n)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		ordered := slices.Clone(xs)
		slices.Sort(ordered)
		finish(start, 6)
		total += orderSum(ordered)
	}
	report("list_sort", 6, total)
}

func runSortBy() {
	xs := unsorted(n)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		ordered := slices.Clone(xs)
		slices.SortStableFunc(ordered, func(a, b int64) int {
			ka, kb := key(a), key(b)
			switch {
			case ka < kb:
				return -1
			case ka > kb:
				return 1
			}
			return 0
		})
		finish(start, 7)
		total += orderSum(ordered)
	}
	report("list_sort_by", 7, total)
}

func runHasHit() {
	xs := make([]int64, m)
	for i := range xs {
		xs[i] = int64(i)
	}
	var total int64
	start := tick()
	for i := 0; i < lookups; i++ {
		if slices.Contains(xs, int64(i%m)) {
			total++
		}
	}
	finish(start, 8)
	report("list_has_hit", 8, total)
}

func runHasMiss() {
	xs := make([]int64, m)
	for i := range xs {
		xs[i] = int64(i)
	}
	var total int64
	start := tick()
	for i := 0; i < lookups; i++ {
		if slices.Contains(xs, int64(m+i)) {
			total++
		}
	}
	finish(start, 9)
	report("list_has_miss", 9, total)
}

func main() {
	runAppend()
	runGet()
	runSet()
	runSlice()
	runConcat()
	runReverse()
	runSort()
	runSortBy()
	runHasHit()
	runHasMiss()
}
