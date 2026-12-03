//go:build !windows

package main

import "time"

var latencyOrigin = time.Now()

type latencyClock struct{}

func (*latencyClock) nowNS() int64 { return time.Since(latencyOrigin).Nanoseconds() }
