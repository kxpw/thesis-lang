package main

import (
	"encoding/json"
	"fmt"
	"os"
	"reflect"
	"strconv"
	"time"
)

func parse(src []byte) any {
	var v any
	if err := json.Unmarshal(src, &v); err != nil {
		panic(err)
	}
	return v
}

func encode(v any) []byte {
	b, err := json.Marshal(v)
	if err != nil {
		panic(err)
	}
	return b
}

func main() {
	mode := os.Args[1]
	src, err := os.ReadFile(os.Args[2])
	if err != nil {
		panic(err)
	}
	n, err := strconv.Atoi(os.Args[3])
	if err != nil {
		panic(err)
	}
	verify := len(os.Args) > 4 && os.Args[4] == "verify"
	var v, last any
	var encoded []byte
	good := 0
	if mode == "text" {
		v = parse(src)
	}
	step := func() {
		switch mode {
		case "parse":
			last = parse(src)
		case "text":
			encoded = encode(v)
		case "round":
			value := parse(src)
			if reflect.DeepEqual(value, parse(encode(value))) {
				good++
			}
		case "reject":
			var unused any
			if json.Unmarshal(src, &unused) != nil {
				good++
			}
		default:
			panic("unknown mode")
		}
	}
	step()
	step()
	good = 0
	start := time.Now()
	for i := 0; i < n; i++ {
		step()
	}
	elapsed := time.Since(start).Nanoseconds()
	fmt.Println(elapsed)
	switch mode {
	case "parse":
		if verify {
			fmt.Printf("%s\n", encode(last))
		}
	case "text":
		if verify {
			fmt.Printf("%s\n", encoded)
		}
	case "round":
		if good != n {
			panic("round trip failed")
		}
		fmt.Println("ok")
	case "reject":
		if good != n {
			panic("invalid input accepted")
		}
		fmt.Println("rejected")
	}
}
