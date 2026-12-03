package main

import (
	"math/bits"
	"syscall"
	"unsafe"
)

// Reuse one output cell per measuring worker. Passing a fresh address through
// syscall on every sample would add heap allocations to the allocation workload.
type latencyClock struct{ ticks int64 }

var kernel = syscall.NewLazyDLL("kernel32.dll")
var performanceCounter = kernel.NewProc("QueryPerformanceCounter")
var performanceFrequency = readCounter(kernel.NewProc("QueryPerformanceFrequency"), new(int64))
var latencyOrigin = readCounter(performanceCounter, new(int64))

func readCounter(proc *syscall.LazyProc, out *int64) int64 {
	ok, _, err := proc.Call(uintptr(unsafe.Pointer(out)))
	if ok == 0 {
		panic(err)
	}
	return *out
}

func (clock *latencyClock) nowNS() int64 {
	elapsed := readCounter(performanceCounter, &clock.ticks) - latencyOrigin
	high, low := bits.Mul64(uint64(elapsed), 1_000_000_000)
	ns, _ := bits.Div64(high, low, uint64(performanceFrequency))
	return int64(ns)
}
