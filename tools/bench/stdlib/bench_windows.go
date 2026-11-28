//go:build windows

// Shared clock and report helper for the stdlib benchmark's Go programs.
//
// time.Now's monotonic reading is coarser than the intervals these cases measure
// on some Windows configurations (a 500 microsecond write loop can report zero),
// so this reads QueryPerformanceCounter directly. Every language in the benchmark
// times with a high-resolution monotonic clock; this keeps Go comparable.
package main

import (
	"fmt"
	"syscall"
	"unsafe"
)

var stage [64]int64
var frequency int64 = 1

var (
	kernel32  = syscall.NewLazyDLL("kernel32.dll")
	queryPerf = kernel32.NewProc("QueryPerformanceCounter")
	perfFreq  = kernel32.NewProc("QueryPerformanceFrequency")
)

func init() {
	var rate int64
	perfFreq.Call(uintptr(unsafe.Pointer(&rate)))
	if rate > 0 {
		frequency = rate
	}
}

func tick() int64 {
	var counter int64
	queryPerf.Call(uintptr(unsafe.Pointer(&counter)))
	return counter
}

func finish(start int64, slot int) {
	delta := tick() - start
	stage[slot] += delta * 1000000000 / frequency
}

func report(name string, slot int, checksum int64) {
	fmt.Println(name, stage[slot], checksum)
}
