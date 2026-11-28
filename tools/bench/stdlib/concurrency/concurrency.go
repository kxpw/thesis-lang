package main

import "sync"

const (
	tasks  = 8
	rSpawn = 32
	rSum   = 8
	work   = 1000000
	seg    = work / tasks
)

func bump(x int64) int64 { return x + 1 }

// spawnRound runs one round of the spawn/join case: launch tasks goroutines,
// collect their results by index, then add them in index order.
func spawnRound(base int64) int64 {
	var wg sync.WaitGroup
	var results [tasks]int64
	wg.Add(tasks)
	for i := 0; i < tasks; i++ {
		i := i
		go func() {
			defer wg.Done()
			results[i] = bump(base + int64(i))
		}()
	}
	wg.Wait()
	var total int64
	for _, v := range results {
		total += v
	}
	return total
}

func segSum(xs []int64) int64 {
	var total int64
	for _, x := range xs {
		total += x
	}
	return total
}

// sumRound runs one round of the parallel-sum case: one goroutine per segment,
// results collected by segment index, then added in segment order.
func sumRound(parts [][]int64) int64 {
	var wg sync.WaitGroup
	results := make([]int64, len(parts))
	wg.Add(len(parts))
	for i, part := range parts {
		i, part := i, part
		go func() {
			defer wg.Done()
			results[i] = segSum(part)
		}()
	}
	wg.Wait()
	var total int64
	for _, v := range results {
		total += v
	}
	return total
}

func runSpawnJoin() {
	var total int64
	for r := 0; r < rSpawn; r++ {
		start := tick()
		part := spawnRound(int64(r * tasks))
		finish(start, 0)
		total += part
	}
	report("spawn_join", 0, total)
}

func runParallelSum() {
	// The input is built outside the timed interval; each segment is a slice
	// view, so no data is copied per round.
	data := make([]int64, work)
	for i := range data {
		data[i] = int64(i)
	}
	parts := make([][]int64, tasks)
	for i := 0; i < tasks; i++ {
		parts[i] = data[i*seg : (i+1)*seg]
	}
	var total int64
	for r := 0; r < rSum; r++ {
		start := tick()
		part := sumRound(parts)
		finish(start, 1)
		total += part
	}
	report("parallel_sum", 1, total)
}

func main() {
	runSpawnJoin()
	runParallelSum()
}
