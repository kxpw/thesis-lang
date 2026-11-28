package main

import (
	"strconv"
	"strings"
	"unicode/utf8"
)

const (
	n       = 16384
	r       = 16
	lookups = 32768
	chunk   = 64
)

const (
	presentNeedle = "needle"
	absentNeedle  = "absent"
	prefixHit     = "abcdefghij"
	prefixMiss    = "abcdefghik"
	suffixHit     = "efghijabcd"
	suffixMiss    = "efghijabce"
	trimmed       = "  abcdefghij \t"
)

var (
	blobText   string
	asciiText  string
	mixedText  string
	needleText string
	linesText  string
	fieldsText string
	nums       []int64
	sources    []string

	lastLines []string
	lastParts []string
	lastChars []string
	lastText  string
)

func repeatUnit(unit string, count int) string {
	var out strings.Builder
	out.Grow(len(unit) * count)
	for range count {
		out.WriteString(unit)
	}
	return out.String()
}

func takeChars(text string, count int) string {
	runes := []rune(text)
	if len(runes) > count {
		runes = runes[:count]
	}
	return string(runes)
}

func buildBlob() string {
	return repeatUnit("a你b好", n/4)
}

func buildASCII() string {
	return takeChars(repeatUnit("abcdefghij", (n+9)/10), n)
}

func buildMixed() string {
	return takeChars(repeatUnit("aBcDeFgHiJ", (n+9)/10), n)
}

func buildNeedle() string {
	unit := strings.Repeat("x", 90) + "needle" + "yyyyy"
	return takeChars(repeatUnit(unit, (n+100)/101), n)
}

// BLOB with '\n' after every chunk codepoints, including after the last chunk.
func buildLines(blob string) string {
	var out strings.Builder
	out.Grow(len(blob) + n/chunk)
	count := 0
	for _, ch := range blob {
		out.WriteRune(ch)
		count++
		if count%chunk == 0 {
			out.WriteByte('\n')
		}
	}
	return out.String()
}

// The same chunking separated by ',': every non-final chunk drops its last
// codepoint so the fixture is exactly n codepoints.
func buildFields(blob string) string {
	runes := []rune(blob)
	var out strings.Builder
	out.Grow(n)
	for index := 0; index*chunk < len(runes); index++ {
		if index > 0 {
			out.WriteByte(',')
		}
		start := index * chunk
		end := start + chunk
		if end > len(runes) {
			end = len(runes)
		}
		take := end
		if (index+1)*chunk < n {
			take = end - 1
		}
		for _, ch := range runes[start:take] {
			out.WriteRune(ch)
		}
	}
	return out.String()
}

func splitLines(text string) []string {
	if text == "" {
		return nil
	}
	text = strings.TrimSuffix(text, "\n")
	return strings.Split(text, "\n")
}

func charsOf(text string) []string {
	out := make([]string, 0, len(text))
	for _, ch := range text {
		out = append(out, string(ch))
	}
	return out
}

func codepointSum(text string) int64 {
	var total int64
	for _, ch := range text {
		total += int64(ch)
	}
	return total
}

func digitSum(text string) int64 {
	var total int64
	for i := range len(text) {
		if text[i] >= '0' && text[i] <= '9' {
			total += int64(text[i] - '0')
		}
	}
	return total
}

//go:noinline
func trimOne(text string) string { return strings.TrimSpace(text) }

//go:noinline
func upperOne(text string) string { return strings.ToUpper(text) }

//go:noinline
func lowerOne(text string) string { return strings.ToLower(text) }

//go:noinline
func replaceABC(text string) string { return strings.ReplaceAll(text, "abc", "XYZ") }

//go:noinline
func joinParts(parts []string) string { return strings.Join(parts, ",") }

//go:noinline
func sliceRunes(text string, from, to int) string {
	return string([]rune(text)[from:to])
}

func runLen() {
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		total += int64(utf8.RuneCountInString(blobText))
	}
	finish(start, 0)
	report("text_len", 0, total)
}

func runSlice() {
	var part string
	start := tick()
	for pass := 0; pass < r; pass++ {
		part = sliceRunes(blobText, n/4, (3*n)/4)
	}
	finish(start, 1)
	_ = part
	report("text_slice", 1, codepointSum(sliceRunes(blobText, n/4, (3*n)/4))*r)
}

func runContains() {
	var total int64
	start := tick()
	for i := range lookups {
		needle := presentNeedle
		if i%2 != 0 {
			needle = absentNeedle
		}
		if strings.Contains(needleText, needle) {
			total++
		}
	}
	finish(start, 2)
	report("text_contains", 2, total)
}

func runFromInt() {
	outs := make([]string, 0, n)
	start := tick()
	for _, value := range nums {
		outs = append(outs, strconv.FormatInt(value, 10))
	}
	finish(start, 3)
	var total int64
	for _, text := range outs {
		total += digitSum(text)
	}
	report("text_from_int", 3, total)
}

func runToInt() {
	var total int64
	start := tick()
	for _, text := range sources {
		value, _ := strconv.ParseInt(text, 10, 64)
		total += value
	}
	finish(start, 4)
	report("text_to_int", 4, total)
}

func runLines() {
	lastLines = nil
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastLines = splitLines(linesText)
	}
	finish(start, 5)
	var total int64
	for _, line := range lastLines {
		total += int64(utf8.RuneCountInString(line))
	}
	report("text_lines", 5, total*r)
}

func runSplit() {
	lastParts = nil
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastParts = strings.Split(fieldsText, ",")
	}
	finish(start, 6)
	report("text_split", 6, int64(len(lastParts))*r)
}

func runJoin() {
	parts := strings.Split(fieldsText, ",")
	lastText = ""
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastText = joinParts(parts)
	}
	finish(start, 7)
	report("text_join", 7, int64(utf8.RuneCountInString(lastText))*r)
}

func runTrim() {
	lastText = ""
	start := tick()
	for range n {
		lastText = trimOne(trimmed)
	}
	finish(start, 8)
	report("text_trim", 8, int64(utf8.RuneCountInString(lastText))*n)
}

func runStartsWith() {
	var total int64
	start := tick()
	for i := range lookups {
		prefix := prefixHit
		if i%2 != 0 {
			prefix = prefixMiss
		}
		if strings.HasPrefix(asciiText, prefix) {
			total++
		}
	}
	finish(start, 9)
	report("text_starts_with", 9, total)
}

func runEndsWith() {
	var total int64
	start := tick()
	for i := range lookups {
		suffix := suffixHit
		if i%2 != 0 {
			suffix = suffixMiss
		}
		if strings.HasSuffix(asciiText, suffix) {
			total++
		}
	}
	finish(start, 10)
	report("text_ends_with", 10, total)
}

func runFind() {
	var total int64
	start := tick()
	for i := range lookups {
		needle := presentNeedle
		if i%2 != 0 {
			needle = absentNeedle
		}
		at := strings.Index(needleText, needle)
		if at >= 0 {
			total += int64(utf8.RuneCountInString(needleText[:at]))
		}
	}
	finish(start, 11)
	report("text_find", 11, total)
}

func runReplace() {
	lastText = ""
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastText = replaceABC(asciiText)
	}
	finish(start, 12)
	report("text_replace", 12, int64(utf8.RuneCountInString(lastText))*r)
}

func runUpper() {
	lastText = ""
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastText = upperOne(mixedText)
	}
	finish(start, 13)
	report("text_upper", 13, codepointSum(lastText)*r)
}

func runLower() {
	lastText = ""
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastText = lowerOne(mixedText)
	}
	finish(start, 14)
	report("text_lower", 14, codepointSum(lastText)*r)
}

func runChars() {
	lastChars = nil
	start := tick()
	for pass := 0; pass < r; pass++ {
		lastChars = charsOf(blobText)
	}
	finish(start, 15)
	report("text_chars", 15, int64(len(lastChars))*r)
}

func main() {
	blobText = buildBlob()
	asciiText = buildASCII()
	mixedText = buildMixed()
	needleText = buildNeedle()
	linesText = buildLines(blobText)
	fieldsText = buildFields(blobText)
	nums = make([]int64, n)
	for i := range nums {
		nums[i] = int64(i)*7919 - 5000000
	}
	sources = make([]string, n)
	for i, value := range nums {
		sources[i] = strconv.FormatInt(value, 10)
	}

	runLen()
	runSlice()
	runContains()
	runFromInt()
	runToInt()
	runLines()
	runSplit()
	runJoin()
	runTrim()
	runStartsWith()
	runEndsWith()
	runFind()
	runReplace()
	runUpper()
	runLower()
	runChars()
}
