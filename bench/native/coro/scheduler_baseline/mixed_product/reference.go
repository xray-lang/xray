package main

/*
#include <stdint.h>
int64_t mixed_wait_micros(int64_t);
int64_t mixed_cpu_millis(void);
*/
import "C"

import (
	"encoding/json"
	"os"
	"runtime"
	"strconv"
	"sync"
	"time"
)

type sample struct {
	Submitted int64
	Started   int64
	Value     uint64
}

func work(value uint64, rounds int) uint64 {
	for range rounds {
		value = value*6364136223846793005 + 1442695040888963407
	}
	return value
}

func main() {
	if len(os.Args) != 6 {
		panic("expected count, arrival rate, light iterations, blocking iterations, and block delay")
	}
	var args [5]int
	for i := range args {
		value, err := strconv.Atoi(os.Args[i+1])
		if err != nil || value <= 0 {
			panic("invalid positive workload input")
		}
		args[i] = value
	}
	count, rate, light, blocked, delay := args[0], args[1], args[2], args[3], args[4]
	samples := make([]sample, count)
	var wg sync.WaitGroup
	wg.Add(count)
	cpuStart := C.mixed_cpu_millis()
	start := time.Now()
	for i := range samples {
		arrival := start.Add(time.Duration(int64(i) * 1_000_000_000 / int64(rate)))
		if left := time.Until(arrival); left > 0 {
			if C.mixed_wait_micros(C.int64_t((left+999)/1000)) < 0 {
				panic("arrival sleep failed")
			}
		}
		samples[i].Submitted = time.Since(start).Nanoseconds()
		go func(i int) {
			record := &samples[i]
			record.Started = time.Since(start).Nanoseconds()
			seed := uint64(i + 1)
			if i%5 == 0 {
				value := work(seed, blocked)
				waited := C.mixed_wait_micros(C.int64_t(delay))
				if waited < 0 {
					panic("blocking sleep failed")
				}
				record.Value = uint64(waited)*16777216 + (work(value, blocked) & 16777215)
			} else {
				record.Value = work(seed, light) & 16777215
			}
			wg.Done()
		}(i)
	}
	wg.Wait()
	elapsed := time.Since(start).Nanoseconds()
	cpu := C.mixed_cpu_millis()
	if cpuStart < 0 || cpu < cpuStart {
		panic("invalid process CPU time")
	}
	result := struct {
		Elapsed int64
		CPU     int64
		Workers int
		Samples []sample
	}{elapsed, int64(cpu - cpuStart), runtime.GOMAXPROCS(0), samples}
	if err := json.NewEncoder(os.Stdout).Encode(result); err != nil {
		panic(err)
	}
}
