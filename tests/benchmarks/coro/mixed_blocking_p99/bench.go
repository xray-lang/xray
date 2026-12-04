package main

/*
#include <stdint.h>
int64_t mixed_wait_micros(int64_t duration);
*/
import "C"

import (
	"bufio"
	"fmt"
	"os"
	"strconv"
	"sync"
	"syscall"
	"time"
)

func work(rounds, value int64) int64 {
	for i := int64(0); i < rounds; i++ {
		value = (value*48271 + 1) % 2147483647
	}
	return value
}

func processMillis() int64 {
	var usage syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &usage); err != nil {
		panic(err)
	}
	return (usage.Utime.Nano() + usage.Stime.Nano()) / 1000000
}

func main() {
	if len(os.Args) != 6 {
		panic("expected batches, jobs, iterations, gap ms and blocking µs")
	}
	var parameters [5]int64
	for i, argument := range os.Args[1:] {
		value, err := strconv.ParseInt(argument, 10, 64)
		if err != nil {
			panic(err)
		}
		parameters[i] = value
	}
	batches, jobs, rounds, gap, delay := parameters[0], parameters[1], parameters[2], parameters[3], parameters[4]
	samples := make(chan int64, batches*jobs)
	cpu, start := processMillis(), time.Now()
	for batch := int64(0); batch < batches; batch++ {
		released := time.Now()
		var pending sync.WaitGroup
		for job := int64(0); job < jobs; job++ {
			seed := batch*jobs + job + 1
			pending.Add(1)
			go func() {
				defer pending.Done()
				if seed%5 == 1 {
					before := work(rounds/2, seed)
					wait := int64(C.mixed_wait_micros(C.int64_t(delay)))
					if wait < 0 {
						panic("blocking syscall failed")
					}
					result := work(rounds/2, before) % 1000000
					samples <- -(wait*1000000 + result + 1)
				} else {
					wait := time.Since(released).Microseconds()
					result := work(rounds, seed) % 1000000
					samples <- wait*1000000 + result
				}
			}()
		}
		pending.Wait()
		time.Sleep(time.Duration(gap) * time.Millisecond)
	}
	wall := time.Since(start).Nanoseconds()
	elapsedCPU := processMillis() - cpu
	close(samples)
	output := bufio.NewWriter(os.Stdout)
	fmt.Fprintln(output, wall)
	fmt.Fprintln(output, elapsedCPU)
	for sample := range samples {
		fmt.Fprintln(output, sample)
	}
	if err := output.Flush(); err != nil {
		panic(err)
	}
}
