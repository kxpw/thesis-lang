package main

import (
	"strings"
	"unicode/utf8"
)

const (
	n = 65536
	r = 16
)

const pattern = "abc\u4f60\u597d"
const asciiPattern = "abcdefghij"

// Fixtures are built once, before any timed interval.
var (
	text       = cyclicText(pattern, n)
	data       = []byte(text)
	asciiText  = cyclicText(asciiPattern, n)
	asciiBytes = []byte(asciiText)
	codepoints = codepointFixture(n)
)

// sinks keep conversion results observable.
var (
	sinkString string
	sinkBytes  []byte
)

// The first n codepoints of pattern repeated forever.
func cyclicText(str string, size int) string {
	chars := []rune(str)
	var out strings.Builder
	out.Grow(size * 3)
	for i := range size {
		out.WriteRune(chars[i%len(chars)])
	}
	return out.String()
}

func codepointFixture(size int) []int64 {
	result := make([]int64, size)
	for i := range result {
		result[i] = 32 + int64(i%0x2000)
	}
	return result
}

func sumBytes(bytes []byte) int64 {
	var total int64
	for _, b := range bytes {
		total += int64(b)
	}
	return total
}

func runBytesAt() {
	nbytes := len(data)
	var total int64
	start := tick()
	for range r {
		for i := range n {
			total += int64(data[i%nbytes])
		}
	}
	finish(start, 0)
	report("bytes_at", 0, total)
}

func runBytesSlice() {
	begin := len(data) / 4
	end := len(data) / 2
	var total int64
	for range r {
		start := tick()
		part := append([]byte(nil), data[begin:end]...)
		finish(start, 1)
		total += sumBytes(part)
	}
	report("bytes_slice", 1, total)
}

func runBytesLen() {
	var total int64
	for range r {
		start := tick()
		nbytes := len(data)
		finish(start, 2)
		total += int64(nbytes)
	}
	report("bytes_len", 2, total)
}

func runTextBytes() {
	var total int64
	for range r {
		start := tick()
		encoded := []byte(text)
		finish(start, 3)
		total += int64(len(encoded))
		sinkBytes = encoded
	}
	report("text_bytes", 3, total)
}

func runTextFromBytes() {
	var total int64
	for range r {
		start := tick()
		if !utf8.Valid(data) {
			panic("fixture bytes are valid UTF-8")
		}
		decoded := string(data)
		finish(start, 4)
		total += int64(utf8.RuneCountInString(decoded))
		sinkString = decoded
	}
	report("text_from_bytes", 4, total)
}

func runTextFromBytesRange() {
	begin := n / 4
	end := n / 2
	var total int64
	for range r {
		start := tick()
		part := asciiBytes[begin:end]
		if !utf8.Valid(part) {
			panic("fixture bytes are valid UTF-8")
		}
		decoded := string(part)
		finish(start, 5)
		total += int64(utf8.RuneCountInString(decoded))
		sinkString = decoded
	}
	report("text_from_bytes_range", 5, total)
}

//go:noinline
func codepointText(cp int64) string {
	value := rune(cp)
	if !utf8.ValidRune(value) {
		panic("fixture codepoint is valid")
	}
	return string(value)
}

func runTextFromCodepoint() {
	var total int64
	start := tick()
	for _, cp := range codepoints {
		// One codepoint out, so the checksum stays the sum of the codepoints.
		total += cp * int64(utf8.RuneCountInString(codepointText(cp)))
	}
	finish(start, 6)
	report("text_from_codepoint", 6, total)
}

func main() {
	runBytesAt()
	runBytesSlice()
	runBytesLen()
	runTextBytes()
	runTextFromBytes()
	runTextFromBytesRange()
	runTextFromCodepoint()
}
