package main

import (
	"fmt"
	"os"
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
	start := make(chan struct{})
	other := make(chan int)
	go func() {
		create("entered")
		close(start)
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
		<-start
		create("progress")
		other <- 1
	}()
	fmt.Println(<-first + <-other)
}
