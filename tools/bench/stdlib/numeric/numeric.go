package main

import (
	"math/big"
	"strconv"
)

const (
	n     = 4096
	r     = 16
	scale = int64(10000)
)

// ---------- Decimal: fixed four-place scaled integer ----------

func pad4(value int64) string {
	text := strconv.FormatInt(value, 10)
	switch len(text) {
	case 1:
		return "000" + text
	case 2:
		return "00" + text
	case 3:
		return "0" + text
	}
	return text
}

func decimalText(unscaled int64) string {
	sign := ""
	magnitude := unscaled
	if magnitude < 0 {
		sign = "-"
		magnitude = -magnitude
	}
	return sign + strconv.FormatInt(magnitude/scale, 10) + "." + pad4(magnitude%scale)
}

func parseDecimal(text string) int64 {
	at := 0
	negative := false
	if at < len(text) && (text[at] == '-' || text[at] == '+') {
		negative = text[at] == '-'
		at++
	}
	var whole int64
	for at < len(text) && text[at] >= '0' && text[at] <= '9' {
		whole = whole*10 + int64(text[at]-'0')
		at++
	}
	var fraction int64
	places := 0
	if at < len(text) && text[at] == '.' {
		at++
		for at < len(text) && text[at] >= '0' && text[at] <= '9' {
			fraction = fraction*10 + int64(text[at]-'0')
			places++
			at++
		}
	}
	for places < 4 {
		fraction *= 10
		places++
	}
	value := whole*scale + fraction
	if negative {
		return -value
	}
	return value
}

func decimalAdd(left, right int64) int64 { return left + right }

func decimalMul(left, right int64) int64 { return left * right / scale }

func decimalDiv(left, right int64) int64 { return left * scale / right }

func abs64(value int64) int64 {
	if value < 0 {
		return -value
	}
	return value
}

func decimalRound(value int64, places int) int64 {
	if places >= 4 {
		return value
	}
	unit := int64(1)
	for step := 0; step < 4-places; step++ {
		unit *= 10
	}
	quotient := value / unit
	remainder := value % unit
	if remainder != 0 && abs64(remainder)*2 >= unit {
		if value < 0 {
			quotient--
		} else {
			quotient++
		}
	}
	return quotient * unit
}

func intFromDecimal(value int64) int64 { return value / scale }

func asciiDigitSum(text string) int64 {
	var total int64
	for i := 0; i < len(text); i++ {
		if text[i] >= '0' && text[i] <= '9' {
			total += int64(text[i])
		}
	}
	return total
}

func digitSum(text string) int64 {
	var total int64
	for i := 0; i < len(text); i++ {
		if text[i] >= '0' && text[i] <= '9' {
			total += int64(text[i] - '0')
		}
	}
	return total
}

func decLeft() []int64 {
	values := make([]int64, n)
	for i := range values {
		values[i] = (int64(i)*7919)%2000000001 - 1000000000
	}
	return values
}

func decRight() []int64 {
	values := make([]int64, n)
	for i := range values {
		values[i] = (int64(i)*104729)%2000000001 - 1000000000
	}
	return values
}

func decDivisors() []int64 {
	values := make([]int64, n)
	for i := range values {
		values[i] = (int64(i)*104729)%1000000 + 10000
	}
	return values
}

func decimalTexts() []string {
	values := decLeft()
	texts := make([]string, n)
	for i, value := range values {
		texts[i] = decimalText(value)
	}
	return texts
}

func runDecimalFromText() {
	texts := decimalTexts()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		parsed := make([]int64, n)
		for i, text := range texts {
			parsed[i] = parseDecimal(text)
		}
		finish(start, 0)
		for _, value := range parsed {
			total += intFromDecimal(value)
		}
	}
	report("decimal_from_text", 0, total)
}

func runTextFromDecimal() {
	values := decLeft()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		texts := make([]string, n)
		for i, value := range values {
			texts[i] = decimalText(value)
		}
		finish(start, 1)
		for _, text := range texts {
			total += asciiDigitSum(text)
		}
	}
	report("text_from_decimal", 1, total)
}

func runDecimalAdd() {
	left := decLeft()
	right := decRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]int64, n)
		for i := range results {
			results[i] = decimalAdd(left[i], right[i])
		}
		finish(start, 2)
		for _, value := range results {
			total += intFromDecimal(value)
		}
	}
	report("decimal_add", 2, total)
}

func runDecimalMul() {
	left := decLeft()
	right := decRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]int64, n)
		for i := range results {
			results[i] = decimalMul(left[i], right[i])
		}
		finish(start, 3)
		for _, value := range results {
			total += intFromDecimal(value)
		}
	}
	report("decimal_mul", 3, total)
}

func runDecimalDiv() {
	left := decLeft()
	divisors := decDivisors()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]int64, n)
		for i := range results {
			results[i] = decimalDiv(left[i], divisors[i])
		}
		finish(start, 4)
		for _, value := range results {
			total += intFromDecimal(value)
		}
	}
	report("decimal_div", 4, total)
}

func runDecimalRound() {
	values := decLeft()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]int64, n)
		for i, value := range values {
			results[i] = decimalRound(value, i%5)
		}
		finish(start, 5)
		for _, value := range results {
			total += intFromDecimal(value)
		}
	}
	report("decimal_round", 5, total)
}

func runDecimalCompare() {
	left := decLeft()
	right := decRight()
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := range left {
			if left[i] < right[i] {
				total++
			}
		}
	}
	finish(start, 6)
	report("decimal_compare", 6, total)
}

// ---------- BigInt ----------

func bigintValues() []*big.Int {
	base, _ := new(big.Int).SetString("1000000000000000000000000", 10)
	values := make([]*big.Int, n)
	for i := range values {
		term := big.NewInt(int64(i) * 1234567890123)
		values[i] = new(big.Int).Add(base, term)
	}
	return values
}

func bigintRight() []*big.Int {
	values := make([]*big.Int, n)
	for i := range values {
		values[i] = big.NewInt(1000000000000 + int64(i)*7919)
	}
	return values
}

func runBigintFromInt() {
	values := make([]int64, n)
	for i := range values {
		values[i] = int64(i)*1000003 - 2000000000
	}
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		converted := make([]*big.Int, n)
		for i, value := range values {
			converted[i] = big.NewInt(value)
		}
		finish(start, 7)
		for _, value := range converted {
			total += value.Int64()
		}
	}
	report("bigint_from_int", 7, total)
}

func runBigintFromText() {
	values := bigintValues()
	texts := make([]string, n)
	for i, value := range values {
		texts[i] = value.String()
	}
	billion := big.NewInt(1000000000)
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		parsed := make([]*big.Int, n)
		for i, text := range texts {
			value, _ := new(big.Int).SetString(text, 10)
			parsed[i] = value
		}
		finish(start, 8)
		for _, value := range parsed {
			remainder := new(big.Int).Rem(value, billion)
			total += remainder.Int64()
		}
	}
	report("bigint_from_text", 8, total)
}

func runTextFromBigint() {
	values := bigintValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		texts := make([]string, n)
		for i, value := range values {
			texts[i] = value.String()
		}
		finish(start, 9)
		for _, text := range texts {
			total += asciiDigitSum(text)
		}
	}
	report("text_from_bigint", 9, total)
}

func runBigintAdd() {
	left := bigintValues()
	right := bigintRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]*big.Int, n)
		for i := range results {
			results[i] = new(big.Int).Add(left[i], right[i])
		}
		finish(start, 10)
		for _, value := range results {
			total += digitSum(value.String())
		}
	}
	report("bigint_add", 10, total)
}

func runBigintMul() {
	left := bigintValues()
	right := bigintRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]*big.Int, n)
		for i := range results {
			results[i] = new(big.Int).Mul(left[i], right[i])
		}
		finish(start, 11)
		for _, value := range results {
			total += digitSum(value.String())
		}
	}
	report("bigint_mul", 11, total)
}

func runBigintDiv() {
	left := bigintValues()
	right := bigintRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]*big.Int, n)
		for i := range results {
			results[i] = new(big.Int).Quo(left[i], right[i])
		}
		finish(start, 12)
		for _, value := range results {
			total += digitSum(value.String())
		}
	}
	report("bigint_div", 12, total)
}

func runBigintRem() {
	left := bigintValues()
	right := bigintRight()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]*big.Int, n)
		for i := range results {
			results[i] = new(big.Int).Rem(left[i], right[i])
		}
		finish(start, 13)
		for _, value := range results {
			total += digitSum(value.String())
		}
	}
	report("bigint_rem", 13, total)
}

func runBigintNegate() {
	values := bigintValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		results := make([]*big.Int, n)
		for i, value := range values {
			results[i] = new(big.Int).Neg(value)
		}
		finish(start, 14)
		for _, value := range results {
			total += digitSum(value.String())
		}
	}
	report("bigint_negate", 14, total)
}

type bigPair struct {
	left  *big.Int
	right *big.Int
}

func runBigintCompare() {
	left := bigintValues()
	right := bigintRight()
	pairs := make([]bigPair, n)
	for i := range pairs {
		if i%2 == 0 {
			pairs[i] = bigPair{right[i], left[i]}
		} else {
			pairs[i] = bigPair{left[i], right[i]}
		}
	}
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for _, pair := range pairs {
			if pair.left.Cmp(pair.right) == -1 {
				total++
			}
		}
	}
	finish(start, 15)
	report("bigint_compare", 15, total)
}

// ---------- FloatArray ----------

func arrayValues() []float64 {
	values := make([]float64, n)
	for i := range values {
		values[i] = float64(i % 128)
	}
	return values
}

func runFloatarrayNew() {
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		values := make([]float64, n)
		for i := range values {
			values[i] = 1.5
		}
		finish(start, 16)
		total += int64(len(values))
	}
	report("floatarray_new", 16, total)
}

func runFloatarrayFromList() {
	source := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		values := make([]float64, n)
		copy(values, source)
		finish(start, 17)
		for _, value := range values {
			total += int64(value)
		}
	}
	report("floatarray_from_list", 17, total)
}

func runFloatarrayToList() {
	values := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		out := make([]float64, n)
		copy(out, values)
		finish(start, 18)
		for _, value := range out {
			total += int64(value)
		}
	}
	report("floatarray_to_list", 18, total)
}

func runFloatarrayGet() {
	values := arrayValues()
	var total float64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := range n {
			total += values[i]
		}
	}
	finish(start, 19)
	report("floatarray_get", 19, int64(total))
}

func runFloatarraySet() {
	values := make([]float64, n)
	start := tick()
	for pass := 0; pass < r; pass++ {
		for i := range n {
			values[i] = float64(i%64) + 0.25
		}
	}
	finish(start, 20)
	var total float64
	for _, value := range values {
		total += value
	}
	report("floatarray_set", 20, int64(total))
}

func runFloatarraySlice() {
	values := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		part := make([]float64, (3*n)/4-n/4)
		copy(part, values[n/4:(3*n)/4])
		finish(start, 21)
		var summed float64
		for _, value := range part {
			summed += value
		}
		total += int64(summed)
	}
	report("floatarray_slice", 21, total)
}

func runFloatarraySum() {
	values := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		var summed float64
		for _, value := range values {
			summed += value
		}
		finish(start, 22)
		total += int64(summed)
	}
	report("floatarray_sum", 22, total)
}

func runFloatarrayMean() {
	values := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		var summed float64
		for _, value := range values {
			summed += value
		}
		mean := summed / float64(n)
		finish(start, 23)
		total += int64(mean)
	}
	report("floatarray_mean", 23, total)
}

func runFloatarrayBytesView() {
	values := arrayValues()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		bytes := len(values) * 8
		finish(start, 24)
		total += int64(bytes)
	}
	report("floatarray_bytes_view", 24, total)
}

// ---------- Float / Int conversions ----------

func floatInts() []int64 {
	values := make([]int64, n)
	for i := range values {
		values[i] = int64(i)*12345 - 1000000
	}
	return values
}

func floatTruncs() []float64 {
	values := make([]float64, n)
	for i := range values {
		values[i] = float64(i)*0.75 - 2048.0
	}
	return values
}

func floatTexts() []float64 {
	values := make([]float64, n)
	for i := range values {
		values[i] = float64(i%8000)*0.125 + 0.0625
	}
	return values
}

var floatLiterals = [...]string{
	"1.5", "-0.125", "3.75", "-2.25", "0.5", "123.875", "-10.625", "0.0625",
}

func runFloatFromInt() {
	ints := floatInts()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		floats := make([]float64, n)
		for i, value := range ints {
			floats[i] = float64(value)
		}
		finish(start, 25)
		for _, value := range floats {
			total += int64(value)
		}
	}
	report("float_from_int", 25, total)
}

func runIntFromFloat() {
	values := floatTruncs()
	var total int64
	start := tick()
	for pass := 0; pass < r; pass++ {
		for _, value := range values {
			total += int64(value)
		}
	}
	finish(start, 26)
	report("int_from_float", 26, total)
}

func runTextFromFloat() {
	values := floatTexts()
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		texts := make([]string, n)
		for i, value := range values {
			texts[i] = strconv.FormatFloat(value, 'f', -1, 64)
		}
		finish(start, 27)
		for _, text := range texts {
			total += asciiDigitSum(text)
		}
	}
	report("text_from_float", 27, total)
}

func runTextToFloat() {
	texts := make([]string, n)
	for i := range texts {
		texts[i] = floatLiterals[i%len(floatLiterals)]
	}
	var total int64
	for pass := 0; pass < r; pass++ {
		start := tick()
		values := make([]float64, n)
		for i, text := range texts {
			value, _ := strconv.ParseFloat(text, 64)
			values[i] = value
		}
		finish(start, 28)
		for _, value := range values {
			total += int64(value)
		}
	}
	report("text_to_float", 28, total)
}

func main() {
	runDecimalFromText()
	runTextFromDecimal()
	runDecimalAdd()
	runDecimalMul()
	runDecimalDiv()
	runDecimalRound()
	runDecimalCompare()
	runBigintFromInt()
	runBigintFromText()
	runTextFromBigint()
	runBigintAdd()
	runBigintMul()
	runBigintDiv()
	runBigintRem()
	runBigintNegate()
	runBigintCompare()
	runFloatarrayNew()
	runFloatarrayFromList()
	runFloatarrayToList()
	runFloatarrayGet()
	runFloatarraySet()
	runFloatarraySlice()
	runFloatarraySum()
	runFloatarrayMean()
	runFloatarrayBytesView()
	runFloatFromInt()
	runIntFromFloat()
	runTextFromFloat()
	runTextToFloat()
}
