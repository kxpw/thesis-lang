package main

import "slices"

const (
	listN    = 512
	cmp      = 2500
	rounds   = 4
	smallN   = 64
	variants = 6
)

const (
	missing = iota
	detail
)

// eqError is the field-carrying error enum; the tag is compared before the field.
type eqError struct {
	kind int
	code int64
}

// result is Result<List<Int>, EqError>: Ok(list) or Err(err).
type result struct {
	ok   bool
	list []int64
	err  eqError
}

func okResult(xs []int64) result { return result{ok: true, list: xs} }
func errResult(e eqError) result { return result{err: e} }

// resultsEqual is the structural equality Go's == cannot express for slices.
func resultsEqual(a, b result) bool {
	if a.ok != b.ok {
		return false
	}
	if a.ok {
		return slices.Equal(a.list, b.list)
	}
	return a.err == b.err
}

// The shared List<Int> fixture: 1, 4, 7, ...
func listBase(n int) []int64 {
	xs := make([]int64, n)
	for i := range xs {
		xs[i] = int64(i)*3 + 1
	}
	return xs
}

// listBase with its last element changed: a scan fails only at the end.
func listMiss(n int) []int64 {
	xs := listBase(n)
	xs[n-1]++
	return xs
}

// The 64-element Ok payload for the Result case: -100, -95, -90, ...
func smallBase(n int) []int64 {
	xs := make([]int64, n)
	for i := range xs {
		xs[i] = int64(i)*5 - 100
	}
	return xs
}

// smallBase with its last element changed.
func smallChanged(n int) []int64 {
	xs := smallBase(n)
	xs[n-1]++
	return xs
}

func runHit() {
	a := listBase(listN)
	b := listBase(listN)
	var total int64
	start := tick()
	for pass := 0; pass < rounds; pass++ {
		for i := 0; i < cmp; i++ {
			if slices.Equal(a, b) {
				total++
			}
		}
	}
	finish(start, 0)
	report("equal_list_hit", 0, total)
}

func runMiss() {
	a := listBase(listN)
	b := listMiss(listN)
	var total int64
	start := tick()
	for pass := 0; pass < rounds; pass++ {
		for i := 0; i < cmp; i++ {
			if slices.Equal(a, b) {
				total++
			}
		}
	}
	finish(start, 1)
	report("equal_list_miss", 1, total)
}

func runResult() {
	okA := okResult(smallBase(smallN))
	okB := okResult(smallBase(smallN))
	okChanged := okResult(smallChanged(smallN))
	err7a := errResult(eqError{detail, 7})
	err7b := errResult(eqError{detail, 7})
	err8 := errResult(eqError{detail, 8})
	missingA := errResult(eqError{missing, 0})
	missingB := errResult(eqError{missing, 0})
	var total int64
	start := tick()
	for pass := 0; pass < rounds; pass++ {
		for i := 0; i < cmp; i++ {
			// The pair is chosen from the loop position, so no comparison folds
			// to a constant and every equality branch of the type is exercised.
			var same bool
			switch i % variants {
			case 0:
				same = resultsEqual(okA, okB)
			case 1:
				same = resultsEqual(okA, okChanged)
			case 2:
				same = resultsEqual(err7a, err7b)
			case 3:
				same = resultsEqual(err7a, err8)
			case 4:
				same = resultsEqual(missingA, missingB)
			default:
				same = resultsEqual(okA, err7a)
			}
			if same {
				total++
			}
		}
	}
	finish(start, 2)
	report("equal_result", 2, total)
}

func main() {
	runHit()
	runMiss()
	runResult()
}
