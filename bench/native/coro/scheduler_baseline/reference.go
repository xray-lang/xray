// Go reference workloads for the scheduler. Each invocation measures a fresh process.
package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"net"
	"os"
	"runtime"
	"sort"
	"strconv"
	"sync"
	"time"
)

type measurement struct {
	Value    float64            `json:"value"`
	Unit     string             `json:"unit"`
	Checksum uint64             `json:"checksum"`
	Details  map[string]float64 `json:"details,omitempty"`
}

func result(value float64, unit string, checksum uint64) measurement {
	return measurement{Value: value, Unit: unit, Checksum: checksum}
}

func spawn(n int) measurement {
	start := time.Now()
	results := make([]chan int, n)
	for i := range results {
		results[i] = make(chan int, 1)
		go func(i int, out chan<- int) { out <- i + 1 }(i, results[i])
	}
	var sum uint64
	for _, ch := range results {
		sum += uint64(<-ch)
	}
	return result(float64(time.Since(start).Nanoseconds())/float64(n), "ns/task", sum)
}

func ping(n int) measurement {
	request, reply := make(chan int), make(chan int)
	start := time.Now()
	go func() {
		for i := 0; i < n; i++ {
			reply <- (<-request) + 1
		}
	}()
	var sum uint64
	for i := 0; i < n; i++ {
		request <- i
		sum += uint64(<-reply)
	}
	return result(float64(time.Since(start).Nanoseconds())/float64(n), "ns/roundtrip", sum)
}

func parked(n int) measurement {
	release := make(chan struct{})
	var ready, done sync.WaitGroup
	ready.Add(n)
	done.Add(n)
	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	for i := 0; i < n; i++ {
		go func() { ready.Done(); <-release; done.Done() }()
	}
	ready.Wait()
	runtime.GC()
	runtime.ReadMemStats(&after)
	close(release)
	done.Wait()
	delta := func(a, b uint64) float64 { return (float64(b) - float64(a)) / float64(n) }
	m := result(delta(before.Sys, after.Sys), "bytes/task", uint64(n))
	m.Details = map[string]float64{"stack_bytes_per_task": delta(before.StackInuse, after.StackInuse), "heap_bytes_per_task": delta(before.HeapAlloc, after.HeapAlloc)}
	return m
}

func sleepAll(n int) measurement {
	var done sync.WaitGroup
	done.Add(n)
	results := make([]uint8, n)
	start := time.Now()
	for i := range results {
		go func(i int) {
			before := time.Now()
			time.Sleep(100 * time.Millisecond)
			if time.Since(before) < 100*time.Millisecond {
				panic("timer fired early")
			}
			results[i] = 1
			done.Done()
		}(i)
	}
	done.Wait()
	elapsed := time.Since(start)
	var completed uint64
	for _, x := range results {
		completed += uint64(x)
	}
	return result(float64(elapsed.Nanoseconds()), "ns/all", completed)
}

const streams = 8
const echoBytes = 1024

func serveEcho(listener net.Listener, done chan<- struct{}) {
	var peers sync.WaitGroup
	for i := 0; i < streams; i++ {
		conn, err := listener.Accept()
		if err != nil {
			panic(err)
		}
		peers.Add(1)
		go func(conn net.Conn) {
			defer peers.Done()
			defer conn.Close()
			body := make([]byte, echoBytes)
			for {
				_, err := io.ReadFull(conn, body)
				if err == io.EOF {
					return
				}
				if err != nil {
					panic(err)
				}
				if _, err := conn.Write(body); err != nil {
					panic(err)
				}
			}
		}(conn)
	}
	peers.Wait()
	close(done)
}

func echo(n int) measurement {
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		panic(err)
	}
	defer listener.Close()
	serverDone := make(chan struct{})
	go serveEcho(listener, serverDone)
	var clients sync.WaitGroup
	startGate := make(chan struct{})
	results := make([]uint64, streams)
	for k := range results {
		conn, err := net.Dial("tcp4", listener.Addr().String())
		if err != nil {
			panic(err)
		}
		clients.Add(1)
		go func(k int, conn net.Conn) {
			defer clients.Done()
			defer conn.Close()
			data, back := make([]byte, echoBytes), make([]byte, echoBytes)
			for i := range data {
				data[i] = byte(k + i)
			}
			<-startGate
			for i := k; i < n; i += streams {
				binary.LittleEndian.PutUint64(data, uint64(i+1))
				if _, err := conn.Write(data); err != nil {
					panic(err)
				}
				if _, err := io.ReadFull(conn, back); err != nil {
					panic(err)
				}
				if !bytes.Equal(data, back) {
					panic("echo payload mismatch")
				}
				results[k] += binary.LittleEndian.Uint64(back)
			}
		}(k, conn)
	}
	start := time.Now()
	close(startGate)
	clients.Wait()
	elapsed := time.Since(start)
	<-serverDone
	var sum uint64
	for _, s := range results {
		sum += s
	}
	return result(float64(n)*echoBytes/elapsed.Seconds(), "echoed-bytes/s", sum)
}

func p99(samples []int64) float64 {
	sort.Slice(samples, func(i, j int) bool { return samples[i] < samples[j] })
	return float64(samples[len(samples)-1-len(samples)/100])
}

func allocating(n int) measurement {
	// Each worker times allocation, page writes, and insertion in its live ring.
	// The fixed worker count keeps the heap workload constant across machines.
	const workers, live, blockBytes = 32, 32, 16384
	samples := make([]int64, n)
	sums := make([]uint64, workers)
	var done sync.WaitGroup
	gate := make(chan struct{})
	for k := range sums {
		done.Add(1)
		go func(k int) {
			defer done.Done()
			var ring [live][]byte
			var clock latencyClock
			<-gate
			for i := k; i < n; i += workers {
				start := clock.nowNS()
				block := make([]byte, blockBytes)
				for page := 0; page < len(block); page += 4096 {
					block[page] = byte(i)
				}
				ring[(i/workers)%live] = block
				samples[i] = clock.nowNS() - start
				sums[k] += uint64(block[12288])
			}
			runtime.KeepAlive(ring)
		}(k)
	}
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	close(gate)
	done.Wait()
	runtime.ReadMemStats(&after)
	var total uint64
	for _, s := range sums {
		total += s
	}
	bytesAllocated := after.TotalAlloc - before.TotalAlloc
	if bytesAllocated < uint64(n)*blockBytes {
		panic("allocation workload did not reach the heap")
	}
	m := result(p99(samples), "ns/p99", total)
	m.Details = map[string]float64{"allocated_bytes_per_task": float64(bytesAllocated) / float64(n), "gc_cycles": float64(after.NumGC - before.NumGC)}
	return m
}

// A runtime-sized affine recurrence keeps each task CPU-bound. The independent
// oracle uses exponentiation of affine maps modulo 2^64.
func recurrence(seed uint64, n int) uint64 {
	for i := 0; i < n; i++ {
		seed = seed*6364136223846793005 + 1442695040888963407
	}
	return seed
}

func compute(n int) measurement {
	const tasks = 64
	var done sync.WaitGroup
	done.Add(tasks)
	results := make([]uint64, tasks)
	start := time.Now()
	for i := range results {
		go func(i int) { results[i] = recurrence(uint64(i+1), n); done.Done() }(i)
	}
	done.Wait()
	elapsed := time.Since(start)
	var sum uint64
	for _, s := range results {
		sum += s
	}
	return result(float64(elapsed.Nanoseconds()), "ns/all", sum)
}

func fib(n int) uint64 {
	if n < 2 {
		return uint64(n)
	}
	return fib(n-1) + fib(n-2)
}

var workloads = map[string]func(int) measurement{
	"spawn": spawn, "ping": ping, "parked": parked, "sleep": sleepAll, "echo": echo,
	"alloc": allocating, "compute": compute,
}

func main() {
	if len(os.Args) != 3 {
		panic("expected workload count")
	}
	name := os.Args[1]
	n, err := strconv.Atoi(os.Args[2])
	if err != nil || n < 1 || n > 10000000 {
		panic("count out of range")
	}
	if name == "fib" {
		if n > 46 {
			panic("fib input too large")
		}
		fmt.Println(fib(n))
		return
	}
	work := workloads[name]
	if work == nil {
		panic("unknown or unbuilt workload: " + name)
	}
	m := work(n)
	if math.IsNaN(m.Value) || math.IsInf(m.Value, 0) {
		panic("non-finite result")
	}
	if m.Details == nil {
		m.Details = make(map[string]float64)
	}
	m.Details["gomaxprocs"] = float64(runtime.GOMAXPROCS(0))
	m.Details["available_cpus"] = float64(runtime.NumCPU())
	if err := json.NewEncoder(os.Stdout).Encode(m); err != nil {
		panic(err)
	}
}
