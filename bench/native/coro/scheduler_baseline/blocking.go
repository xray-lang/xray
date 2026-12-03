// This workload measures an OS thread in a synchronous foreign call.
package main

/*
#cgo windows CFLAGS: -DXR_OS_WINDOWS -D_WIN32_WINNT=0x0602
#ifndef XR_OS_WINDOWS
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <sys/resource.h>
#include <time.h>
static int block_100us(void) {
    struct timespec remaining = {0, 100000};
    while (nanosleep(&remaining, &remaining) != 0) {
        if (errno != EINTR) return -1;
    }
    return 0;
}
static double cpu_seconds(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return -1;
    return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec +
        (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static int block_100us(void) {
    LARGE_INTEGER due;
    due.QuadPart = -1000;
    HANDLE t = CreateWaitableTimerExW(NULL, NULL, 2, TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!t) return -1;
    int ok = SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE) &&
             WaitForSingleObject(t, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(t);
    return ok ? 0 : -1;
}
static double cpu_seconds(void) {
    FILETIME created, ended, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user)) return -1;
    ULARGE_INTEGER k, u;
    k.LowPart=kernel.dwLowDateTime; k.HighPart=kernel.dwHighDateTime;
    u.LowPart=user.dwLowDateTime; u.HighPart=user.dwHighDateTime;
    return ((double)k.QuadPart + (double)u.QuadPart) / 1e7;
}
#endif
*/
import "C"

import (
	"math"
	"math/rand"
	"os"
	"runtime"
	"strconv"
	"sync"
	"time"
)

func init() {
	workloads["mixed"] = mixed
	workloads["calibrate"] = calibrate
}

// Compute the same recurrence in logarithmic time to verify every task after
// the timed interval, including both CPU segments around the blocking call.
func expectedWork(seed uint64, count int) uint64 {
	a, b := uint64(6364136223846793005), uint64(1442695040888963407)
	for count > 0 {
		if (count & 1) != 0 {
			seed = seed*a + b
		}
		b *= a + 1
		a *= a
		count >>= 1
	}
	return seed
}

func calibrate(n int) measurement {
	start := time.Now()
	v := recurrence(1, n)
	elapsed := time.Since(start)
	if v != expectedWork(1, n) || elapsed <= 0 {
		panic("invalid CPU calibration")
	}
	return result(float64(n)/elapsed.Seconds()/1e6, "iterations/us", v)
}

func mixed(n int) measurement {
	if n < 10 {
		panic("mixed needs at least ten tasks")
	}
	loops, err := strconv.Atoi(os.Getenv("XRAY_BENCH_MIXED_ITERATIONS_PER_US"))
	if err != nil || loops < 1 || loops > 1000000 {
		panic("expected calibrated mixed iterations per us")
	}
	perUS := float64(loops)
	rate := 120000
	if value := os.Getenv("XRAY_BENCH_MIXED_RATE"); value != "" {
		var err error
		rate, err = strconv.Atoi(value)
		if err != nil || rate < 1 || rate > 1000000 {
			panic("invalid mixed arrival rate")
		}
	}
	type task struct {
		clock     latencyClock
		loops     int
		wait      int64
		submitLag int64
		result    uint64
	}
	tasks := make([]task, n)
	rng := rand.New(rand.NewSource(335))
	for i := range tasks {
		if i%5 == 0 {
			tasks[i].loops = int(math.Max(1, 20*perUS))
		} else {
			tasks[i].loops = int(math.Max(1, 50*perUS*rng.ExpFloat64()))
		}
	}
	var done sync.WaitGroup
	done.Add(n)
	cpuStart := float64(C.cpu_seconds())
	var clock latencyClock
	start := clock.nowNS()
	for i := range tasks {
		arrival := start + int64(i)*1_000_000_000/int64(rate)
		if left := arrival - clock.nowNS(); left > 0 {
			time.Sleep(time.Duration(left))
		}
		tasks[i].submitLag = clock.nowNS() - arrival
		go func(i int, arrival int64) {
			defer done.Done()
			t := &tasks[i]
			t.wait = t.clock.nowNS() - arrival
			v := recurrence(uint64(i+1), t.loops)
			if i%5 == 0 {
				if C.block_100us() != 0 {
					panic("native 100us sleep failed")
				}
				v = recurrence(v, t.loops)
			}
			t.result = v
		}(i, arrival)
	}
	done.Wait()
	elapsed := time.Duration(clock.nowNS() - start)
	cpuEnd := float64(C.cpu_seconds())
	if cpuStart < 0 || cpuEnd <= cpuStart {
		panic("process CPU clock unavailable")
	}
	var sum uint64
	var waits, lags []int64
	for i, t := range tasks {
		count := t.loops
		if i%5 == 0 {
			count *= 2
		} else if i >= n/10 {
			waits = append(waits, t.wait)
			lags = append(lags, t.submitLag)
		}
		if t.result != expectedWork(uint64(i+1), count) {
			panic("CPU work mismatch")
		}
		sum += uint64(i + 1)
	}
	m := result(p99(waits), "ns/p99", sum)
	m.Details = map[string]float64{"requested_tasks_per_s": float64(rate), "completed_tasks_per_s": float64(n) / elapsed.Seconds(),
		"cpu_fraction":      (cpuEnd - cpuStart) / elapsed.Seconds() / float64(runtime.GOMAXPROCS(0)),
		"blocking_fraction": float64((n+4)/5) / float64(n), "producer_lag_p99_ns": p99(lags), "iterations_per_us": perUS}
	return m
}
