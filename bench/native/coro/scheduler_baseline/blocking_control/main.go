package main

import (
	"fmt"
	"os"
	"time"
)

func create(name string) {
	f, err := os.Create(name)
	if err != nil {
		panic(err)
	}
	if err := f.Close(); err != nil {
		panic(err)
	}
}

func main() {
	first := make(chan int)
	other := make(chan int)
	go func() {
		create("entered")
		f, err := os.Open("data.fifo")
		if err != nil {
			panic(err)
		}
		if err := f.Close(); err != nil {
			panic(err)
		}
		first <- 41
	}()
	go func() {
		for {
			_, err := os.Stat("observe")
			if err == nil {
				break
			}
			if !os.IsNotExist(err) {
				panic(err)
			}
			time.Sleep(time.Millisecond)
		}
		create("progress")
		other <- 1
	}()
	fmt.Println(<-first + <-other)
}
