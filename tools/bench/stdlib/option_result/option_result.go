package main

// Option/Result construction, tag dispatch and error propagation, using the same
// algorithm and checksum as option_result.ths / .rs / .py.
//
// Go has no Option or Result type, so the two stand-ins below are the explicit
// tagged values the language would ask for: an `opt` carries a presence flag and
// a `res` carries an error code (codeOk means the payload is valid). The clock and
// the report helper come from the shared bench_windows.go built next to this file.

const (
	calls          = 500000
	passes         = 8
	optionMod      = 1000
	resultMod      = 997
	chainMod       = 1000
	chainSecondMod = 997
	errValue       = 7919
)

// code is the Err payload; codeBad is the only failure this workload produces.
type code int

const (
	codeOk  code = 0
	codeBad code = 1
)

// opt stands in for Option<Int>: a payload plus its presence flag.
type opt struct {
	value   int64
	present bool
}

// res stands in for Result<Int, code>: codeOk means the payload is valid.
type res struct {
	value int64
	code  code
}

func classify(n int64) opt {
	if n%optionMod == 0 {
		return opt{}
	}
	return opt{value: n, present: true}
}

func checked(n int64) res {
	if n%resultMod == 0 {
		return res{code: codeBad}
	}
	return res{value: n}
}

func chainFirst(n int64) res {
	if n%chainMod == 0 {
		return res{code: codeBad}
	}
	return res{value: n + 1}
}

func chainSecond(x int64) res {
	if x%chainSecondMod == 0 {
		return res{code: codeBad}
	}
	return res{value: x * 2}
}

// chain runs two fallible steps and passes a failure on unchanged.
func chain(n int64) res {
	first := chainFirst(n)
	if first.code != codeOk {
		return first
	}
	second := chainSecond(first.value)
	if second.code != codeOk {
		return second
	}
	return second
}

func runOptionMatch() {
	var total int64
	for pass := 0; pass < passes; pass++ {
		start := tick()
		for i := int64(0); i < calls; i++ {
			if value := classify(i); value.present {
				total += value.value
			}
		}
		finish(start, 0)
	}
	report("option_match", 0, total)
}

func runResultMatch() {
	var total int64
	for pass := 0; pass < passes; pass++ {
		start := tick()
		for i := int64(0); i < calls; i++ {
			switch value := checked(i); value.code {
			case codeOk:
				total += value.value
			default:
				total += errValue
			}
		}
		finish(start, 1)
	}
	report("result_match", 1, total)
}

func runResultChain() {
	var total int64
	for pass := 0; pass < passes; pass++ {
		start := tick()
		for i := int64(0); i < calls; i++ {
			switch value := chain(i); value.code {
			case codeOk:
				total += value.value
			default:
				total += errValue
			}
		}
		finish(start, 2)
	}
	report("result_chain", 2, total)
}

func main() {
	runOptionMatch()
	runResultMatch()
	runResultChain()
}
