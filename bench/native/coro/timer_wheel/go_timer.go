// Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
package main

import (
	"fmt"
	"os"
	"strconv"
	"time"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: timer COUNT")
		os.Exit(1)
	}
	n, err := strconv.Atoi(os.Args[1])
	if err != nil || n < 1 {
		fmt.Fprintln(os.Stderr, "COUNT must be positive")
		os.Exit(1)
	}
	start := time.Now()
	for i := 0; i < n; i++ {
		t := time.NewTimer(time.Duration(1000+i%5000) * time.Millisecond)
		if !t.Stop() {
			fmt.Fprintln(os.Stderr, "timer expired before stop")
			os.Exit(1)
		}
	}
	fmt.Printf("{\"set_cancel_ns\":%.6f}\n", float64(time.Since(start).Nanoseconds())/float64(n))
}
