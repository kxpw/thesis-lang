// 基准的 Go 参考实现（对照组「Go」）。
//
// **一个文件实现全部任务**：`main` 按 `BENCH_TASK` 环境变量（没有就按二进制所在
// 目录名）选要跑哪个任务。`selftest.py` 会把这份文件复制成每个任务的
// `reference/go/<task>/main.go`，`go build` 出来的可执行文件就叫 `app`。
//
// 风格上刻意写成「正常人的 Go」：标准库 `bufio` / `sort` / `strings` / `os`，
// 不做花哨的抽象，因为它的作用是对照。
package main

import (
	"bufio"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

// ---------------------------------------------------------------- 公共工具

func readAll() string {
	data, _ := io.ReadAll(os.Stdin)
	return string(data)
}

// splitLines 按 '\n' 切行：末尾没有换行的那一段也算一行；末尾有换行时不额外产生空行。
func splitLines(text string) []string {
	if text == "" {
		return nil
	}
	parts := strings.Split(text, "\n")
	if strings.HasSuffix(text, "\n") {
		parts = parts[:len(parts)-1]
	}
	return parts
}

func writeOut(text string) { os.Stdout.WriteString(text) }

func writeErr(text string) { os.Stderr.WriteString(text) }

func wordsOf(text string) []string {
	return strings.Fields(text)
}

func parseUint(text string) (int64, bool) {
	s := strings.TrimSpace(text)
	if s == "" {
		return 0, false
	}
	v, err := strconv.ParseInt(s, 10, 64)
	if err != nil {
		return 0, false
	}
	return v, true
}

// hundredths 把 total/count 表示成「百分之一」的整数，四舍五入、一半远离零。
func hundredths(total, count int64) int64 {
	if count == 0 {
		return 0
	}
	scaled := total * 100
	if scaled < 0 {
		return -((-scaled*2 + count) / (2 * count))
	}
	return (scaled*2 + count) / (2 * count)
}

func fmt2(units int64) string {
	sign := ""
	value := units
	if units < 0 {
		sign = "-"
		value = -units
	}
	return fmt.Sprintf("%s%d.%02d", sign, value/100, value%100)
}

func linesOut(lines []string) string {
	var b strings.Builder
	for _, line := range lines {
		b.WriteString(line)
		b.WriteString("\n")
	}
	return b.String()
}

// ---------------------------------------------------------------- 主分派

func main() {
	task := os.Getenv("BENCH_TASK")
	if task == "" {
		// 没有环境变量时按自身路径推：`.../reference/go/<task>/app`。
		dir := filepath.Base(filepath.Dir(os.Args[0]))
		if strings.HasPrefix(dir, "_") {
			dir = dir[1:]
		}
		task = dir
	}
	data := readAll()
	args := os.Args[1:]
	code := run(task, args, data)
	os.Exit(code)
}

type solver func(args []string, data string) int

func okText(text string) int {
	writeOut(text)
	return 0
}

func run(task string, args []string, data string) int {
	switch task {
	// ---------------- wc 类
	case "wc-bytes":
		return okText(fmt.Sprintf("%d\n", len(data)))
	case "wc-lines":
		return okText(fmt.Sprintf("%d\n", len(splitLines(data))))
	case "wc-words":
		return okText(fmt.Sprintf("%d\n", len(wordsOf(data))))
	case "wc-max-line-len":
		best := 0
		for _, line := range splitLines(data) {
			if len(line) > best {
				best = len(line)
			}
		}
		return okText(fmt.Sprintf("%d\n", best))
	case "wc-chars":
		return okText(fmt.Sprintf("%d\n", len([]rune(data))))

	// ---------------- grep 类
	case "grep-pattern":
		needle := argOr(args, 0, "")
		var kept []string
		for _, line := range splitLines(data) {
			if strings.Contains(line, needle) {
				kept = append(kept, line)
			}
		}
		return okText(linesOut(kept))
	case "grep-exclude":
		needle := argOr(args, 0, "")
		var kept []string
		for _, line := range splitLines(data) {
			if !strings.Contains(line, needle) {
				kept = append(kept, line)
			}
		}
		return okText(linesOut(kept))
	case "grep-count":
		needle := argOr(args, 0, "")
		count := 0
		for _, line := range splitLines(data) {
			if strings.Contains(line, needle) {
				count++
			}
		}
		return okText(fmt.Sprintf("%d\n", count))

	// ---------------- uniq / sort
	case "uniq-consecutive":
		var out []string
		for _, line := range splitLines(data) {
			if len(out) == 0 || out[len(out)-1] != line {
				out = append(out, line)
			}
		}
		return okText(linesOut(out))
	case "sort-lines":
		lines := splitLines(data)
		sort.Strings(lines)
		return okText(linesOut(lines))
	case "sort-numeric":
		var values []int64
		for _, line := range splitLines(data) {
			if v, ok := parseUint(line); ok {
				values = append(values, v)
			}
		}
		sort.Slice(values, func(i, j int) bool { return values[i] < values[j] })
		var b strings.Builder
		for _, v := range values {
			b.WriteString(strconv.FormatInt(v, 10))
			b.WriteString("\n")
		}
		return okText(b.String())
	case "sort-reverse":
		lines := splitLines(data)
		sort.Sort(sort.Reverse(sort.StringSlice(lines)))
		return okText(linesOut(lines))
	case "uniq-count-pairs":
		type group struct {
			line  string
			count int
		}
		var groups []group
		for _, line := range splitLines(data) {
			if n := len(groups); n > 0 && groups[n-1].line == line {
				groups[n-1].count++
			} else {
				groups = append(groups, group{line, 1})
			}
		}
		var b strings.Builder
		for _, g := range groups {
			fmt.Fprintf(&b, "%d %s\n", g.count, g.line)
		}
		return okText(b.String())

	// ---------------- cut / head / tail
	case "cut-fields":
		which, _ := strconv.Atoi(argOr(args, 0, "1"))
		var out []string
		for _, line := range splitLines(data) {
			fields := strings.Split(line, "\t")
			if which >= 1 && which <= len(fields) {
				out = append(out, fields[which-1])
			} else {
				out = append(out, "")
			}
		}
		return okText(linesOut(out))
	case "cut-char-range":
		m, _ := strconv.Atoi(argOr(args, 0, "1"))
		n, _ := strconv.Atoi(argOr(args, 1, "1"))
		var out []string
		for _, line := range splitLines(data) {
			runes := []rune(line)
			lo := m - 1
			if lo < 0 {
				lo = 0
			}
			hi := n
			if hi > len(runes) {
				hi = len(runes)
			}
			if hi <= lo {
				out = append(out, "")
			} else {
				out = append(out, string(runes[lo:hi]))
			}
		}
		return okText(linesOut(out))
	case "head-lines":
		n, _ := strconv.Atoi(argOr(args, 0, "0"))
		lines := splitLines(data)
		if n <= 0 {
			return okText("")
		}
		if n > len(lines) {
			n = len(lines)
		}
		return okText(linesOut(lines[:n]))
	case "tail-lines":
		n, _ := strconv.Atoi(argOr(args, 0, "0"))
		lines := splitLines(data)
		if n <= 0 {
			return okText("")
		}
		if n > len(lines) {
			n = len(lines)
		}
		return okText(linesOut(lines[len(lines)-n:]))
	case "tac-lines":
		lines := splitLines(data)
		var out []string
		for i := len(lines) - 1; i >= 0; i-- {
			out = append(out, lines[i])
		}
		return okText(linesOut(out))
	case "paste-lines":
		lines := splitLines(data)
		var out []string
		for i := 0; i < len(lines); i += 2 {
			if i+1 < len(lines) {
				out = append(out, lines[i]+"\t"+lines[i+1])
			} else {
				out = append(out, lines[i])
			}
		}
		return okText(linesOut(out))
	case "rev-chars":
		var out []string
		for _, line := range splitLines(data) {
			runes := []rune(line)
			for i, j := 0, len(runes)-1; i < j; i, j = i+1, j-1 {
				runes[i], runes[j] = runes[j], runes[i]
			}
			out = append(out, string(runes))
		}
		return okText(linesOut(out))
	case "expand-tabs-eight":
		var b strings.Builder
		column := 0
		for _, r := range data {
			switch r {
			case '\t':
				spaces := 8 - column%8
				for i := 0; i < spaces; i++ {
					b.WriteByte(' ')
				}
				column += spaces
			case '\n':
				b.WriteRune(r)
				column = 0
			default:
				b.WriteRune(r)
				column++
			}
		}
		return okText(b.String())
	case "collapse-blanks":
		var out []string
		wasBlank := false
		for _, line := range splitLines(data) {
			blank := line == ""
			if blank && wasBlank {
				continue
			}
			out = append(out, line)
			wasBlank = blank
		}
		return okText(linesOut(out))
	case "sum-column":
		var sums []int64
		for _, line := range splitLines(data) {
			fields := strings.Split(line, "\t")
			for len(sums) < len(fields) {
				sums = append(sums, 0)
			}
			for i, field := range fields {
				if v, ok := parseUint(field); ok {
					sums[i] += v
				}
			}
		}
		parts := make([]string, len(sums))
		for i, v := range sums {
			parts[i] = strconv.FormatInt(v, 10)
		}
		return okText(strings.Join(parts, "\t") + "\n")

	// ---------------- 文本与数据
	case "freq-words":
		counts := map[string]int{}
		for _, w := range wordsOf(data) {
			counts[w]++
		}
		keys := make([]string, 0, len(counts))
		for k := range counts {
			keys = append(keys, k)
		}
		sort.Slice(keys, func(i, j int) bool {
			if counts[keys[i]] != counts[keys[j]] {
				return counts[keys[i]] > counts[keys[j]]
			}
			return keys[i] < keys[j]
		})
		var b strings.Builder
		for _, k := range keys {
			fmt.Fprintf(&b, "%d %s\n", counts[k], k)
		}
		return okText(b.String())
	case "top-n":
		n, _ := strconv.Atoi(argOr(args, 0, "0"))
		if n <= 0 {
			return okText("")
		}
		seen := map[int64]bool{}
		var values []int64
		for _, line := range splitLines(data) {
			if v, ok := parseUint(line); ok && !seen[v] {
				seen[v] = true
				values = append(values, v)
			}
		}
		sort.Slice(values, func(i, j int) bool { return values[i] > values[j] })
		if n > len(values) {
			n = len(values)
		}
		var b strings.Builder
		for _, v := range values[:n] {
			fmt.Fprintf(&b, "%d\n", v)
		}
		return okText(b.String())
	case "dedupe-preserve":
		seen := map[string]bool{}
		var out []string
		for _, line := range splitLines(data) {
			if seen[line] {
				continue
			}
			seen[line] = true
			out = append(out, line)
		}
		return okText(linesOut(out))
	case "csv-sum-column":
		column, _ := strconv.Atoi(argOr(args, 0, "1"))
		var total int64
		lines := splitLines(data)
		if len(lines) > 0 {
			lines = lines[1:]
		}
		for _, line := range lines {
			fields := strings.Split(line, ",")
			if column >= 1 && column <= len(fields) {
				if v, ok := parseUint(fields[column-1]); ok {
					total += v
				}
			}
		}
		return okText(fmt.Sprintf("%d\n", total))
	case "csv-max-group":
		best := map[string]int64{}
		var order []string
		lines := splitLines(data)
		if len(lines) > 0 {
			lines = lines[1:]
		}
		for _, line := range lines {
			fields := strings.Split(line, ",")
			if len(fields) < 3 {
				continue
			}
			v, ok := parseUint(fields[2])
			if !ok {
				continue
			}
			if cur, seen := best[fields[0]]; !seen {
				best[fields[0]] = v
				order = append(order, fields[0])
			} else if v > cur {
				best[fields[0]] = v
			}
		}
		var b strings.Builder
		for _, k := range order {
			fmt.Fprintf(&b, "%s %d\n", k, best[k])
		}
		return okText(b.String())
	case "csv-filter-column":
		column, _ := strconv.Atoi(argOr(args, 0, "1"))
		threshold, _ := strconv.ParseInt(argOr(args, 1, "0"), 10, 64)
		lines := splitLines(data)
		if len(lines) == 0 {
			return okText("")
		}
		out := []string{lines[0]}
		for _, line := range lines[1:] {
			fields := strings.Split(line, ",")
			raw := ""
			if column >= 1 && column <= len(fields) {
				raw = fields[column-1]
			}
			v, ok := parseUint(raw)
			if !ok {
				v = 0
			}
			if v >= threshold {
				out = append(out, line)
			}
		}
		return okText(linesOut(out))
	case "format-seconds":
		total, _ := strconv.ParseInt(strings.TrimSpace(data), 10, 64)
		return okText(fmt.Sprintf("%02d:%02d:%02d\n", total/3600, (total%3600)/60, total%60))
	case "date-parse":
		var out []string
		for _, line := range splitLines(data) {
			if strings.Contains(line, ".") {
				parts := strings.Split(line, ".")
				d, _ := strconv.Atoi(parts[0])
				m, _ := strconv.Atoi(parts[1])
				out = append(out, fmt.Sprintf("%02d.%02d.%s", d, m, parts[2]))
			} else {
				parts := strings.Split(line, "-")
				d, _ := strconv.Atoi(parts[2])
				m, _ := strconv.Atoi(parts[1])
				out = append(out, fmt.Sprintf("%02d.%02d.%s", d, m, parts[0]))
			}
		}
		return okText(linesOut(out))
	case "date-shift":
		shift, _ := strconv.Atoi(argOr(args, 0, "0"))
		parts := strings.Split(strings.TrimSpace(data), "-")
		year, _ := strconv.Atoi(parts[0])
		month, _ := strconv.Atoi(parts[1])
		day, _ := strconv.Atoi(parts[2])
		step := 1
		if shift < 0 {
			step = -1
			shift = -shift
		}
		for i := 0; i < shift; i++ {
			day += step
			if day > daysInMonth(year, month) {
				day = 1
				month++
				if month > 12 {
					month = 1
					year++
				}
			} else if day < 1 {
				month--
				if month < 1 {
					month = 12
					year--
				}
				day = daysInMonth(year, month)
			}
		}
		return okText(fmt.Sprintf("%04d-%02d-%02d\n", year, month, day))
	case "gcd-sum":
		var b strings.Builder
		for _, line := range splitLines(data) {
			fields := strings.Fields(line)
			if len(fields) < 2 {
				continue
			}
			a, _ := strconv.ParseInt(fields[0], 10, 64)
			c, _ := strconv.ParseInt(fields[1], 10, 64)
			if a < 0 {
				a = -a
			}
			if c < 0 {
				c = -c
			}
			for c != 0 {
				a, c = c, a%c
			}
			fmt.Fprintf(&b, "%d\n", a)
		}
		return okText(b.String())
	case "luhn-check":
		var b strings.Builder
		for _, line := range splitLines(data) {
			digits := []byte(strings.TrimSpace(line))
			total := 0
			for i := len(digits) - 1; i >= 0; i-- {
				d := int(digits[i] - '0')
				if (len(digits)-1-i)%2 == 1 {
					d *= 2
					if d > 9 {
						d -= 9
					}
				}
				total += d
			}
			if total%10 == 0 {
				b.WriteString("valid\n")
			} else {
				b.WriteString("invalid\n")
			}
		}
		return okText(b.String())
	case "wrap-text":
		width, _ := strconv.Atoi(argOr(args, 0, "0"))
		var out []string
		current := ""
		for _, word := range wordsOf(data) {
			if current == "" {
				current = word
			} else if len([]rune(current))+1+len([]rune(word)) <= width {
				current += " " + word
			} else {
				out = append(out, current)
				current = word
			}
		}
		if current != "" {
			out = append(out, current)
		}
		return okText(linesOut(out))
	case "ini-get":
		section := argOr(args, 0, "")
		key := argOr(args, 1, "")
		current := ""
		for _, line := range splitLines(data) {
			stripped := strings.TrimSpace(line)
			if stripped == "" || strings.HasPrefix(stripped, "#") {
				continue
			}
			if strings.HasPrefix(stripped, "[") && strings.HasSuffix(stripped, "]") {
				current = stripped[1 : len(stripped)-1]
				continue
			}
			if current != section || !strings.Contains(stripped, "=") {
				continue
			}
			name, value, _ := strings.Cut(stripped, "=")
			if strings.TrimSpace(name) == key {
				writeOut(strings.TrimSpace(value) + "\n")
				return 0
			}
		}
		writeOut("NOT FOUND\n")
		return 1
	case "trim-lines":
		var out []string
		for _, line := range splitLines(data) {
			trimmed := strings.Trim(line, " \t\r")
			if trimmed != "" {
				out = append(out, trimmed)
			}
		}
		return okText(linesOut(out))

	// ---------------- 路径与文件
	case "path-basename":
		var out []string
		for _, line := range splitLines(data) {
			p := strings.TrimRight(line, "/\\")
			if i := strings.LastIndexAny(p, "/\\"); i >= 0 {
				p = p[i+1:]
			}
			out = append(out, p)
		}
		return okText(linesOut(out))
	case "path-dirname":
		var out []string
		for _, line := range splitLines(data) {
			p := strings.TrimRight(line, "/\\")
			if i := strings.LastIndexAny(p, "/\\"); i >= 0 {
				out = append(out, p[:i])
			} else {
				out = append(out, ".")
			}
		}
		return okText(linesOut(out))
	case "join-paths":
		dir := argOr(args, 0, "")
		rel := argOr(args, 1, "")
		if strings.HasPrefix(rel, "/") {
			return okText(normalizePosix(rel) + "\n")
		}
		joined := rel
		if dir != "" {
			joined = dir + "/" + rel
		}
		return okText(normalizePosix(joined) + "\n")
	case "list-dir-sorted":
		dir := argOr(args, 0, ".")
		suffix := argOr(args, 1, "")
		entries, err := os.ReadDir(dir)
		if err != nil {
			return okText("")
		}
		var names []string
		for _, entry := range entries {
			if entry.IsDir() || !strings.HasSuffix(entry.Name(), suffix) {
				continue
			}
			names = append(names, entry.Name())
		}
		sort.Strings(names)
		return okText(linesOut(names))
	case "word-count-file":
		raw, err := os.ReadFile(argOr(args, 0, ""))
		if err != nil {
			writeErr("no such file\n")
			return 1
		}
		text := string(raw)
		return okText(fmt.Sprintf("%d %d %d\n", len(splitLines(text)), len(wordsOf(text)), len(raw)))
	case "cat-files":
		var b strings.Builder
		for _, path := range args {
			if raw, err := os.ReadFile(path); err == nil {
				b.Write(raw)
			}
		}
		return okText(b.String())
	case "replace-in-file":
		source := argOr(args, 0, "")
		needle := argOr(args, 1, "")
		replacement := argOr(args, 2, "")
		raw, err := os.ReadFile(source)
		if err != nil {
			writeErr("no such file\n")
			return 1
		}
		text := string(raw)
		if needle != "" {
			text = strings.ReplaceAll(text, needle, replacement)
		}
		target := filepath.Join(filepath.Dir(source), "out.txt")
		if err := os.WriteFile(target, []byte(text), 0o644); err != nil {
			writeErr("write failed\n")
			return 1
		}
		return 0
	case "write-lines-filtered":
		source := argOr(args, 0, "")
		target := argOr(args, 1, "")
		raw, err := os.ReadFile(source)
		if err != nil {
			writeErr("no such file\n")
			return 1
		}
		var kept []string
		for _, line := range splitLines(string(raw)) {
			if len([]rune(line)) >= 3 {
				kept = append(kept, line)
			}
		}
		if err := os.WriteFile(target, []byte(linesOut(kept)), 0o644); err != nil {
			writeErr("write failed\n")
			return 1
		}
		return 0
	case "count-by-ext":
		dir := argOr(args, 0, ".")
		entries, err := os.ReadDir(dir)
		if err != nil {
			return okText("")
		}
		counts := map[string]int{}
		for _, entry := range entries {
			if entry.IsDir() {
				continue
			}
			name := entry.Name()
			ext := "(none)"
			if i := strings.LastIndex(name, "."); i >= 0 {
				ext = name[i:]
			}
			counts[ext]++
		}
		keys := make([]string, 0, len(counts))
		for k := range counts {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		var b strings.Builder
		for _, k := range keys {
			fmt.Fprintf(&b, "%s %d\n", k, counts[k])
		}
		return okText(b.String())
	case "total-bytes-recursive":
		total := int64(0)
		walk(argOr(args, 0, "."), func(path string) {
			if info, err := os.Stat(path); err == nil {
				total += info.Size()
			}
		})
		return okText(fmt.Sprintf("%d\n", total))
	case "find-by-suffix":
		root := argOr(args, 0, ".")
		suffix := argOr(args, 1, "")
		var hits []string
		walkRel(root, "", func(rel string) {
			if strings.HasSuffix(rel, suffix) {
				hits = append(hits, rel)
			}
		})
		sort.Strings(hits)
		return okText(linesOut(hits))
	case "args-flags":
		var options, positions []string
		for _, a := range args {
			if strings.HasPrefix(a, "--") && strings.Contains(a, "=") {
				options = append(options, a)
			} else {
				positions = append(positions, a)
			}
		}
		sort.SliceStable(options, func(i, j int) bool {
			return strings.SplitN(options[i], "=", 2)[0] < strings.SplitN(options[j], "=", 2)[0]
		})
		return okText(linesOut(append(options, positions...)))

	// ---------------- 数据
	case "csv-average":
		column, _ := strconv.Atoi(argOr(args, 0, "1"))
		var total int64
		var count int64
		lines := splitLines(data)
		if len(lines) > 0 {
			lines = lines[1:]
		}
		for _, line := range lines {
			fields := strings.Split(line, ",")
			if column >= 1 && column <= len(fields) {
				if v, ok := parseUint(fields[column-1]); ok {
					total += v
					count++
				}
			}
		}
		if count == 0 {
			return okText("n/a\n")
		}
		return okText(fmt2(hundredths(total, count)) + "\n")
	case "json-query":
		var document any
		if err := json.Unmarshal([]byte(data), &document); err != nil {
			writeErr("bad json\n")
			return 1
		}
		path := strings.Split(argOr(args, 0, ""), ".")
		current := document
		for _, part := range path {
			object, isObject := current.(map[string]any)
			if !isObject {
				writeOut("null\n")
				return 1
			}
			next, present := object[part]
			if !present {
				writeOut("null\n")
				return 1
			}
			current = next
		}
		return okText(jsonRender(current) + "\n")
	case "json-flatten-keys":
		var document map[string]any
		if err := json.Unmarshal([]byte(data), &document); err != nil {
			writeErr("bad json\n")
			return 1
		}
		pairs := map[string]string{}
		flatten(document, "", pairs)
		keys := make([]string, 0, len(pairs))
		for k := range pairs {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		var b strings.Builder
		for _, k := range keys {
			fmt.Fprintf(&b, "%s=%s\n", k, pairs[k])
		}
		return okText(b.String())
	case "log-status-counts":
		counts := map[string]int{}
		for _, line := range splitLines(data) {
			fields := strings.Split(line, " ")
			if len(fields) < 6 {
				continue
			}
			counts[fields[4]]++
		}
		keys := make([]string, 0, len(counts))
		for k := range counts {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		var b strings.Builder
		for _, k := range keys {
			fmt.Fprintf(&b, "%s %d\n", k, counts[k])
		}
		return okText(b.String())
	case "log-top-bytes":
		limit, _ := strconv.Atoi(argOr(args, 0, "0"))
		if limit <= 0 {
			return okText("")
		}
		totals := map[string]int64{}
		for _, line := range splitLines(data) {
			fields := strings.Split(line, " ")
			if len(fields) < 6 {
				continue
			}
			v, ok := parseUint(fields[5])
			if !ok {
				v = 0
			}
			totals[fields[3]] += v
		}
		keys := make([]string, 0, len(totals))
		for k := range totals {
			keys = append(keys, k)
		}
		sort.Slice(keys, func(i, j int) bool {
			if totals[keys[i]] != totals[keys[j]] {
				return totals[keys[i]] > totals[keys[j]]
			}
			return keys[i] < keys[j]
		})
		if limit > len(keys) {
			limit = len(keys)
		}
		var b strings.Builder
		for _, k := range keys[:limit] {
			fmt.Fprintf(&b, "%s %d\n", k, totals[k])
		}
		return okText(b.String())
	case "summary-stats":
		var values []int64
		for _, line := range splitLines(data) {
			if v, ok := parseUint(line); ok {
				values = append(values, v)
			}
		}
		if len(values) == 0 {
			return okText("0 0 0 0 0.00\n")
		}
		var total, lo, hi int64
		lo = values[0]
		hi = values[0]
		for _, v := range values {
			total += v
			if v < lo {
				lo = v
			}
			if v > hi {
				hi = v
			}
		}
		count := int64(len(values))
		return okText(fmt.Sprintf("%d %d %d %d %s\n", count, total, lo, hi, fmt2(hundredths(total, count))))
	case "histogram-buckets":
		width, _ := strconv.Atoi(argOr(args, 0, "1"))
		counts := map[int64]int{}
		for _, line := range splitLines(data) {
			v, ok := parseUint(line)
			if !ok {
				continue
			}
			bucket := v / int64(width)
			if v < 0 && v%int64(width) != 0 {
				bucket--
			}
			counts[bucket]++
		}
		keys := make([]int64, 0, len(counts))
		for k := range counts {
			keys = append(keys, k)
		}
		sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
		var b strings.Builder
		for _, k := range keys {
			fmt.Fprintf(&b, "%d %d %s\n", k*int64(width), counts[k], strings.Repeat("#", counts[k]))
		}
		return okText(b.String())
	case "run-length-encode":
		var out []string
		for _, line := range splitLines(data) {
			runes := []rune(line)
			var b strings.Builder
			for i := 0; i < len(runes); {
				j := i
				for j < len(runes) && runes[j] == runes[i] {
					j++
				}
				fmt.Fprintf(&b, "%c%d", runes[i], j-i)
				i = j
			}
			out = append(out, b.String())
		}
		return okText(linesOut(out))
	case "run-length-decode":
		var decoded []string
		for index, line := range splitLines(data) {
			text, ok := decodeRun(line)
			if !ok {
				writeErr(fmt.Sprintf("bad line %d\n", index+1))
				return 1
			}
			decoded = append(decoded, text)
		}
		return okText(linesOut(decoded))
	case "merge-sorted":
		left, err1 := os.ReadFile(argOr(args, 0, ""))
		right, err2 := os.ReadFile(argOr(args, 1, ""))
		if err1 != nil || err2 != nil {
			writeErr("no such file\n")
			return 1
		}
		a := splitLines(string(left))
		c := splitLines(string(right))
		var merged []string
		i, j := 0, 0
		for i < len(a) && j < len(c) {
			if a[i] <= c[j] {
				merged = append(merged, a[i])
				i++
			} else {
				merged = append(merged, c[j])
				j++
			}
		}
		merged = append(merged, a[i:]...)
		merged = append(merged, c[j:]...)
		return okText(linesOut(merged))
	case "diff-lines":
		first, err := os.ReadFile(argOr(args, 0, ""))
		if err != nil {
			writeErr("no such file\n")
			return 1
		}
		excluded := map[string]bool{}
		if second, err := os.ReadFile(argOr(args, 1, "")); err == nil {
			for _, line := range splitLines(string(second)) {
				excluded[line] = true
			}
		}
		seen := map[string]bool{}
		var out []string
		for _, line := range splitLines(string(first)) {
			if excluded[line] || seen[line] {
				continue
			}
			seen[line] = true
			out = append(out, line)
		}
		return okText(linesOut(out))
	case "base64-encode":
		return okText(base64.StdEncoding.EncodeToString([]byte(data)) + "\n")
	case "hex-dump":
		raw := []byte(data)
		var b strings.Builder
		for start := 0; start < len(raw); start += 8 {
			end := start + 8
			if end > len(raw) {
				end = len(raw)
			}
			for i := start; i < end; i++ {
				if i > start {
					b.WriteByte(' ')
				}
				fmt.Fprintf(&b, "%02x", raw[i])
			}
			b.WriteByte('\n')
		}
		return okText(b.String())
	case "multi-step-cli":
		return runMultiStep(args)
	}
	writeErr("no solver for task " + task + "\n")
	return 3
}

// ---------------------------------------------------------------- 辅助

func argOr(args []string, index int, fallback string) string {
	if index < len(args) {
		return args[index]
	}
	return fallback
}

func daysInMonth(year, month int) int {
	switch month {
	case 1, 3, 5, 7, 8, 10, 12:
		return 31
	case 4, 6, 9, 11:
		return 30
	}
	if year%4 == 0 && (year%100 != 0 || year%400 == 0) {
		return 29
	}
	return 28
}

// normalizePosix 按 POSIX 规则规范化路径；`..` 越过根之后保留。
func normalizePosix(path string) string {
	absolute := strings.HasPrefix(path, "/")
	var parts []string
	for _, part := range strings.Split(path, "/") {
		switch {
		case part == "" || part == ".":
			continue
		case part == ".." && len(parts) > 0 && parts[len(parts)-1] != "..":
			parts = parts[:len(parts)-1]
		default:
			parts = append(parts, part)
		}
	}
	body := strings.Join(parts, "/")
	if absolute {
		return "/" + body
	}
	if body == "" {
		return "."
	}
	return body
}

func walk(root string, visit func(path string)) {
	entries, err := os.ReadDir(root)
	if err != nil {
		return
	}
	for _, entry := range entries {
		full := filepath.Join(root, entry.Name())
		if entry.IsDir() {
			walk(full, visit)
		} else {
			visit(full)
		}
	}
}

func walkRel(root, prefix string, visit func(rel string)) {
	entries, err := os.ReadDir(root)
	if err != nil {
		return
	}
	for _, entry := range entries {
		rel := entry.Name()
		if prefix != "" {
			rel = prefix + "/" + entry.Name()
		}
		full := filepath.Join(root, entry.Name())
		if entry.IsDir() {
			walkRel(full, rel, visit)
		} else {
			visit(rel)
		}
	}
}

func jsonRender(value any) string {
	switch v := value.(type) {
	case nil:
		return "null"
	case bool:
		if v {
			return "true"
		}
		return "false"
	case string:
		return v
	case float64:
		return strconv.FormatInt(int64(v), 10)
	default:
		return "."
	}
}

func flatten(object map[string]any, prefix string, out map[string]string) {
	for key, value := range object {
		path := key
		if prefix != "" {
			path = prefix + "." + key
		}
		if nested, ok := value.(map[string]any); ok {
			flatten(nested, path, out)
			continue
		}
		out[path] = jsonRender(value)
	}
}

// decodeRun 解码一行行程编码；不合法返回 ok=false。
func decodeRun(line string) (string, bool) {
	if line == "" {
		return "", true
	}
	runes := []rune(line)
	var b strings.Builder
	i := 0
	for i < len(runes) {
		ch := runes[i]
		if ch >= '0' && ch <= '9' {
			return "", false
		}
		i++
		start := i
		for i < len(runes) && runes[i] >= '0' && runes[i] <= '9' {
			i++
		}
		if start == i {
			return "", false
		}
		count, err := strconv.Atoi(string(runes[start:i]))
		if err != nil || count == 0 {
			return "", false
		}
		b.WriteString(strings.Repeat(string(ch), count))
	}
	return b.String(), true
}

func readFileText(path string) (string, bool) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return "", false
	}
	return string(raw), true
}

func runMultiStep(args []string) int {
	if len(args) == 0 {
		writeErr("usage\n")
		return 2
	}
	switch args[0] {
	case "count":
		if len(args) != 2 {
			writeErr("usage\n")
			return 2
		}
		text, ok := readFileText(args[1])
		if !ok {
			writeErr("no such file\n")
			return 1
		}
		writeOut(fmt.Sprintf("%d\n", len(splitLines(text))))
		return 0
	case "upper":
		if len(args) != 3 {
			writeErr("usage\n")
			return 2
		}
		text, ok := readFileText(args[1])
		if !ok {
			writeErr("no such file\n")
			return 1
		}
		if err := os.WriteFile(args[2], []byte(strings.ToUpper(text)), 0o644); err != nil {
			writeErr("write failed\n")
			return 1
		}
		return 0
	case "append":
		if len(args) != 3 {
			writeErr("usage\n")
			return 2
		}
		file, err := os.OpenFile(args[1], os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o644)
		if err != nil {
			writeErr("no such file\n")
			return 1
		}
		defer file.Close()
		writer := bufio.NewWriter(file)
		writer.WriteString(args[2])
		writer.Flush()
		return 0
	case "verify":
		if len(args) != 3 {
			writeErr("usage\n")
			return 2
		}
		text, ok := readFileText(args[1])
		if !ok {
			writeErr("no such file\n")
			return 1
		}
		actual := len(splitLines(text))
		want, _ := strconv.Atoi(args[2])
		if actual == want {
			writeOut("ok\n")
		} else {
			writeOut(fmt.Sprintf("mismatch %d\n", actual))
		}
		return 0
	}
	writeErr("usage\n")
	return 2
}
