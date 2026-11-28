package main

const (
	n = 16384
	r = 16
)

func buildSet(count int) map[int]struct{} {
	s := make(map[int]struct{}, count)
	for i := range count {
		s[i] = struct{}{}
	}
	return s
}

func sumSet(s map[int]struct{}) int64 {
	var total int64
	for x := range s {
		total += int64(x)
	}
	return total
}

//go:noinline
func newSet() map[int]struct{} {
	return make(map[int]struct{})
}

//go:noinline
func setsEqual(a, b map[int]struct{}) bool {
	if len(a) != len(b) {
		return false
	}
	for x := range a {
		if _, ok := b[x]; !ok {
			return false
		}
	}
	return true
}

func runNewEmpty() {
	var total int64
	start := tick()
	for range n * r {
		s := newSet()
		total += int64(len(s))
	}
	finish(start, 0)
	report("set_new_empty", 0, total)
}

func runNewSingle() {
	var total int64
	start := tick()
	for i := range n * r {
		s := make(map[int]struct{})
		s[i%n] = struct{}{}
		total += int64(len(s))
	}
	finish(start, 1)
	report("set_new_single", 1, total)
}

func runAdd() {
	var total int64
	for range r {
		start := tick()
		s := make(map[int]struct{})
		for i := range n {
			s[i] = struct{}{}
		}
		finish(start, 2)
		total += sumSet(s)
	}
	report("set_add", 2, total)
}

func runAddDup() {
	var total int64
	for range r {
		start := tick()
		s := make(map[int]struct{})
		for i := range n {
			s[i] = struct{}{}
		}
		for i := range n {
			s[i] = struct{}{}
		}
		finish(start, 3)
		total += int64(len(s))
	}
	report("set_add_dup", 3, total)
}

func runHasHit() {
	s := buildSet(n)
	var total int64
	start := tick()
	for i := range n * r {
		if _, ok := s[i%n]; ok {
			total++
		}
	}
	finish(start, 4)
	report("set_has_hit", 4, total)
}

func runHasMiss() {
	s := buildSet(n)
	var total int64
	start := tick()
	for i := range n * r {
		if _, ok := s[n+i]; ok {
			total++
		}
	}
	finish(start, 5)
	report("set_has_miss", 5, total)
}

func runRemoveHit() {
	var total int64
	for range r {
		s := buildSet(n)
		start := tick()
		for i := range n {
			delete(s, i)
		}
		finish(start, 6)
		total += int64(len(s))
	}
	report("set_remove_hit", 6, total)
}

func runRemoveMiss() {
	s := buildSet(n)
	var total int64
	start := tick()
	for i := range n * r {
		delete(s, n+i)
	}
	finish(start, 7)
	total = int64(len(s))
	report("set_remove_miss", 7, total)
}

func runIter() {
	s := buildSet(n)
	var total int64
	start := tick()
	for range r {
		for x := range s {
			total += int64(x)
		}
	}
	finish(start, 8)
	report("set_iter", 8, total)
}

func runEqual() {
	a := buildSet(n)
	b := buildSet(n)
	var total int64
	start := tick()
	for range r {
		if setsEqual(a, b) {
			total++
		}
	}
	finish(start, 9)
	report("set_equal", 9, total)
}

func main() {
	runNewEmpty()
	runNewSingle()
	runAdd()
	runAddDup()
	runHasHit()
	runHasMiss()
	runRemoveHit()
	runRemoveMiss()
	runIter()
	runEqual()
}
