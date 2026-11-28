package main

const (
	calls    = 1000000
	r        = 8
	captureK = int64(5)
)

// The higher-order function: call the closure twice.
func applyTwice(f func(int64) int64, x int64) int64 {
	return f(f(x))
}

// Pick a closure out of the runtime table and call it. The slot comes from a
// runtime variable and this helper is not inlined, so the call stays indirect.
//
//go:noinline
func dynCall(table []func(int64) int64, idx int, x int64) int64 {
	return table[idx%len(table)](x)
}

func runClosureCall() {
	f := func(x int64) int64 { return x*3 + 7 }
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < calls; i++ {
			total += f(int64(i))
		}
	}
	finish(start, 0)
	report("closure_call", 0, total)
}

func runClosureCapture() {
	k := captureK
	f := func(x int64) int64 { return x + k }
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < calls; i++ {
			total += f(int64(i))
		}
	}
	finish(start, 1)
	report("closure_capture", 1, total)
}

func runClosureHigherOrder() {
	f := func(x int64) int64 { return x*3 + 7 }
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < calls; i++ {
			total += applyTwice(f, int64(i))
		}
	}
	finish(start, 2)
	report("closure_higher_order", 2, total)
}

func runClosureDyn() {
	k0, k1, k2, k3 := int64(3), int64(5), int64(7), int64(11)
	table := []func(int64) int64{
		func(x int64) int64 { return x * k0 },
		func(x int64) int64 { return x * k1 },
		func(x int64) int64 { return x * k2 },
		func(x int64) int64 { return x * k3 },
	}
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := 0; i < calls; i++ {
			total += dynCall(table, i, int64(i))
		}
	}
	finish(start, 3)
	report("closure_dyn", 3, total)
}

func main() {
	runClosureCall()
	runClosureCapture()
	runClosureHigherOrder()
	runClosureDyn()
}
