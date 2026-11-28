package main

const (
	calls   = 250000
	recordR = 8
	depth   = 14
	treeR   = 16
)

const leaves = 1 << depth

// A single-variant record: `enum Point(x: Int, y: Int)`.
type point struct {
	x, y int64
}

type inner struct {
	value int64
}

type outer struct {
	inner inner
}

// Recursive type: a leaf has no children, a branch owns two boxed sub-trees.
type node struct {
	value int64
	left  *node
	right *node
}

func buildTree(seed, span int64) *node {
	if span == 1 {
		return &node{value: seed}
	}
	half := span / 2
	return &node{left: buildTree(seed, half), right: buildTree(seed+half, half)}
}

func treeSum(n *node) int64 {
	if n.left == nil {
		return n.value
	}
	return treeSum(n.left) + treeSum(n.right)
}

// An opaque 1 keeps the loop counter a runtime value, so an optimizing compiler
// cannot fold the fixed-count pure-value workload into a closed form.
//
//go:noinline
func opaqueStep(v int64) int64 { return v }

func runField() {
	var total int64
	for pass := 0; pass < recordR; pass++ {
		step := opaqueStep(1)
		start := tick()
		for i := int64(0); i < calls; i += step {
			p := point{x: i, y: i + 1}
			total += p.x + p.y
		}
		finish(start, 0)
	}
	report("record_field", 0, total)
}

func runNested() {
	var total int64
	for pass := 0; pass < recordR; pass++ {
		step := opaqueStep(1)
		start := tick()
		for i := int64(0); i < calls; i += step {
			o := outer{inner: inner{value: i}}
			total += o.inner.value
		}
		finish(start, 1)
	}
	report("record_nested", 1, total)
}

func runTreeBuild() {
	var total int64
	for pass := 0; pass < treeR; pass++ {
		start := tick()
		tree := buildTree(0, leaves)
		finish(start, 2)
		total += treeSum(tree)
	}
	report("record_tree_build", 2, total)
}

func runTreeWalk() {
	tree := buildTree(0, leaves)
	var total int64
	start := tick()
	for pass := 0; pass < treeR; pass++ {
		total += treeSum(tree)
	}
	finish(start, 3)
	report("record_tree_walk", 3, total)
}

func main() {
	runField()
	runNested()
	runTreeBuild()
	runTreeWalk()
}
