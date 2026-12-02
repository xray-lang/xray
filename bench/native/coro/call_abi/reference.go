// Ordinary Go control for the same workloads, inputs, and unsigned arithmetic.
package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

const arraySize = 65536

var bias uint64 = 12345
var data [arraySize]uint64

func fib(n uint64) uint64 {
	if n < 2 {
		return n
	}
	return fib(n-1) + fib(n-2)
}

func handler(env *uint64, x uint64) uint64 {
	return x + *env
}

var stored = handler

func runStored(n uint64) uint64 {
	var sum uint64
	fn := stored
	for i := uint64(0); i < n; i++ {
		sum += fn(&bias, i)
	}
	return sum
}

func runRare(passes uint64) uint64 {
	var sum uint64
	fn := stored
	for pass := uint64(0); pass < passes; pass++ {
		for i := range data {
			x := data[i]
			if x&4095 == 0 {
				sum += fn(&bias, x)
			}
			sum += x*31 + (x >> 7)
		}
	}
	return sum
}

func main() {
	if len(os.Args) != 4 {
		os.Exit(2)
	}
	n, err := strconv.ParseUint(os.Args[2], 10, 64)
	if err != nil || n == 0 {
		os.Exit(2)
	}
	trip, err := strconv.ParseUint(os.Args[3], 10, 64)
	if err != nil || trip != ^uint64(0) {
		os.Exit(2)
	}
	var run func(uint64) uint64
	switch os.Args[1] {
	case "fib":
		if n > 44 {
			os.Exit(2)
		}
		run = fib
	case "stored":
		run = runStored
	case "rare":
		seed := uint64(88172645463325252)
		for i := range data {
			seed ^= seed << 13
			seed ^= seed >> 7
			seed ^= seed << 17
			data[i] = seed >> 8
		}
		run = runRare
	default:
		os.Exit(2)
	}
	start := time.Now()
	value := run(n)
	elapsed := time.Since(start)
	fmt.Printf("%d %d 0 0 0 0\n", elapsed.Nanoseconds(), value)
}
