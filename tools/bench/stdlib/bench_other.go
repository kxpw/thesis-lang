//go:build !windows

// Shared clock and report helper for the stdlib benchmark's Go programs.
package main

import (
	"fmt"
	"time"
)

var stage [64]int64

func tick() int64 { return time.Now().UnixNano() }

func finish(start int64, slot int) {
	stage[slot] += time.Now().UnixNano() - start
}

func report(name string, slot int, checksum int64) {
	fmt.Println(name, stage[slot], checksum)
}
