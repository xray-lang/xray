package main

import "syscall"

func processCPUms() int64 {
	h, err := syscall.GetCurrentProcess()
	if err != nil {
		panic(err)
	}
	var created, exited, kernel, user syscall.Filetime
	if err := syscall.GetProcessTimes(h, &created, &exited, &kernel, &user); err != nil {
		panic(err)
	}
	ticks := func(t syscall.Filetime) uint64 {
		return (uint64(t.HighDateTime) << 32) | uint64(t.LowDateTime)
	}
	return int64((ticks(kernel) + ticks(user)) / 10000)
}
