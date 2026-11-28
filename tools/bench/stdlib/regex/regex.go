package main

import (
	"fmt"
	"regexp"
	"strings"
	"unicode/utf8"
)

const (
	n       = 8192
	r       = 16
	lookups = 16384
)

var (
	wordRe    = regexp.MustCompile(`^[a-z]+[0-9]+$`)
	findRe    = regexp.MustCompile(`([a-z]+)-([0-9]+)`)
	replaceRe = regexp.MustCompile(`[0-9]+`)
)

func letter(k int) byte {
	return byte('a' + k%26)
}

func word(i int) string {
	return fmt.Sprintf("item%c%d", letter(i), i)
}

// prefixed is `id<x...>: <letter><letter>-<digits> tail`, with a varying prefix width.
func prefixed(i int) string {
	prefix := "id" + strings.Repeat("x", i%4) + ": "
	return fmt.Sprintf("%s%c%c-%d tail", prefix, letter(i), letter(i/26), 1000+i%9000)
}

// digits builds a string with four separate digit runs.
func digits(i int) string {
	return fmt.Sprintf("a%db%dc%dd%d", 10+i%90, 100+i%900, i%10, 1+i%9)
}

func digitText() string {
	var b strings.Builder
	for i := range n {
		b.WriteString(digits(i))
	}
	return b.String()
}

//go:noinline
func runMatch() {
	words := make([]string, n)
	for i := range words {
		words[i] = word(i)
	}
	var total int64
	start := tick()
	for i := range lookups {
		if wordRe.MatchString(words[i%n]) {
			total++
		}
	}
	finish(start, 0)
	report("regex_match", 0, total)
}

//go:noinline
func runFind() {
	rows := make([]string, n)
	for i := range rows {
		rows[i] = prefixed(i)
	}
	var total int64
	start := tick()
	for i := range lookups {
		if loc := findRe.FindStringIndex(rows[i%n]); loc != nil {
			total += int64(loc[0]) + 1
		}
	}
	finish(start, 1)
	report("regex_find", 1, total)
}

//go:noinline
func runReplace() {
	text := digitText()
	outs := make([]string, 0, r)
	start := tick()
	for range r {
		outs = append(outs, replaceRe.ReplaceAllString(text, "#"))
	}
	finish(start, 2)
	// Counting codepoints is checksum work, not part of the replace operation.
	var total int64
	for _, out := range outs {
		total += int64(utf8.RuneCountInString(out))
	}
	report("regex_replace", 2, total)
}

func main() {
	runMatch()
	runFind()
	runReplace()
}
