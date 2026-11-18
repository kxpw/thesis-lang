<!-- 由 tools/gen_stdlib_docs.py 生成：examples/matrix.ths 的 intent 与 example。不要手改。 -->

# matrix

edition 2027

## fn float_value(value: Option<Float>) -> Float

把 Option<Float> 落成 Float，越界读成 0.0。

```text
example float_value(floatarray_get(floatarray_from_list([4.0]), 0)) => 4.0
example float_value(floatarray_get(floatarray_from_list([4.0]), 9)) => 0.0
```

## fn mat_at(matrix: FloatArray, index: Int) -> Float

读第 index 个元素，越界读成 0.0。

```text
example mat_at(floatarray_from_list([1.0, 2.0]), 1) => 2.0
example mat_at(floatarray_from_list([1.0, 2.0]), 9) => 0.0
```

## fn mat_get(matrix: FloatArray, columns: Int, row: Int, column: Int) -> Float

按 (row, column) 读，行主序：`a[i][j] = a[i * columns + j]`。

```text
example mat_get(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 1, 0) => 3.0
example mat_get(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 0, 1) => 2.0
```

## fn mat_equal(left: FloatArray, right: FloatArray) -> Bool

逐元素比较两个矩阵：长度相同、每个元素精确相等。

```text
example mat_equal(floatarray_from_list([1.0, 2.0]), floatarray_from_list([1.0, 2.0])) => true
example mat_equal(floatarray_from_list([1.0, 2.0]), floatarray_from_list([1.0, 3.0])) => false
example mat_equal(floatarray_from_list([1.0]), floatarray_from_list([1.0, 2.0])) => false
```

## fn mat_min(left: Int, right: Int) -> Int

两个整数里较小的那个。

```text
example mat_min(3, 5) => 3
example mat_min(7, 2) => 2
```

## fn mat_zero_sum(rows: Int, columns: Int) -> Float

全零矩阵的和是 0.0，元素个数是 rows × columns。

```text
example mat_zero_sum(2, 3) => 0.0
example mat_zero_sum(0, 5) => 0.0
```

## fn mat_zero_length(rows: Int, columns: Int) -> Int

全零矩阵的元素个数。

```text
example mat_zero_length(2, 3) => 6
example mat_zero_length(0, 5) => 0
```

## fn mat_identity_sum(n: Int) -> Float

单位阵的迹是 n：主对角线 n 个 1.0，其余 0.0。

```text
example mat_identity_sum(3) => 3.0
example mat_identity_sum(1) => 1.0
example mat_identity_sum(0) => 0.0
```

## fn mat_identity_at(n: Int, row: Int, column: Int) -> Float

单位阵的元素：对角线是 1.0，其余是 0.0。

```text
example mat_identity_at(3, 1, 1) => 1.0
example mat_identity_at(3, 0, 1) => 0.0
```

## fn mat_identity_get(n: Int) -> FloatArray

构造一个单位阵（返回 FloatArray，所以没有 example）。

## fn mat_diagonal_sum(values: FloatArray) -> Float

对角阵的和等于对角线元素之和。

```text
example mat_diagonal_sum(floatarray_from_list([2.0, 3.0])) => 5.0
example mat_diagonal_sum(floatarray_from_list([7.0])) => 7.0
```

## fn mat_diagonal_get(values: FloatArray) -> FloatArray

构造对角阵（返回 FloatArray，所以没有 example）。

## fn mat_scale_sum(matrix: FloatArray, factor: Float) -> Float

数乘之后的和：每个元素乘同一个因子，和也乘同一个因子。

```text
example mat_scale_sum(floatarray_from_list([1.0, 2.0]), 3.0) => 9.0
example mat_scale_sum(floatarray_from_list([5.0]), 2.0) => 10.0
```

## fn mat_scale_get(matrix: FloatArray, factor: Float) -> FloatArray

数乘的结果（返回 FloatArray，所以没有 example）。

## fn mat_add_sum(left: FloatArray, right: FloatArray) -> Float

逐元素加之后的和，长度不同时按较短的算。

```text
example mat_add_sum(floatarray_from_list([1.0, 2.0]), floatarray_from_list([3.0, 4.0])) => 10.0
example mat_add_sum(floatarray_from_list([5.0]), floatarray_from_list([6.0])) => 11.0
```

## fn mat_sub_sum(left: FloatArray, right: FloatArray) -> Float

逐元素减之后的和，长度不同时按较短的算。

```text
example mat_sub_sum(floatarray_from_list([5.0, 7.0]), floatarray_from_list([1.0, 2.0])) => 9.0
example mat_sub_sum(floatarray_from_list([5.0]), floatarray_from_list([1.0])) => 4.0
```

## fn mat_dot(left: FloatArray, right: FloatArray, row: Int, column: Int, leftColumns: Int, rightColumns: Int, k: Int, total: Float) -> Float

C[row][column] = Σ_k A[row][k] · B[k][column]，从 k 累加到 leftColumns。

```text
example mat_dot(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 0, 0, 2, 2, 0, 0.0) => 19.0
example mat_dot(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 1, 1, 2, 2, 0, 0.0) => 50.0
```

## fn mat_mul_get(left: FloatArray, leftRows: Int, leftColumns: Int, right: FloatArray, rightColumns: Int) -> FloatArray

朴素三重循环的矩阵乘，返回 C（返回 FloatArray，所以没有 example）。

## fn mat_mul_sum(left: FloatArray, leftRows: Int, leftColumns: Int, right: FloatArray, rightColumns: Int) -> Float

矩阵乘之后所有元素的和：C[i][j] = Σ_k A[i][k]·B[k][j]。

```text
example mat_mul_sum(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([1.0, 0.0, 0.0, 1.0]), 2) => 10.0
example mat_mul_sum(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2) => 134.0
```

## fn mat_mul_element(left: FloatArray, leftRows: Int, leftColumns: Int, right: FloatArray, rightColumns: Int, row: Int, column: Int) -> Float

矩阵乘结果的第 (row, column) 个元素。

```text
example mat_mul_element(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2, 0, 0) => 19.0
example mat_mul_element(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2, 1, 1) => 50.0
```

## fn mat_mul_equal(left: FloatArray, leftRows: Int, leftColumns: Int, right: FloatArray, rightColumns: Int, expected: FloatArray) -> Bool

矩阵乘的结果和期望矩阵逐元素相等。

```text
example mat_mul_equal(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, floatarray_from_list([5.0, 6.0, 7.0, 8.0]), 2, floatarray_from_list([19.0, 22.0, 43.0, 50.0])) => true
```

## fn mat_transpose_get(matrix: FloatArray, rows: Int, columns: Int) -> FloatArray

转置：把 rows×columns 变成 columns×rows（返回 FloatArray，所以没有 example）。

## fn mat_transpose_at(matrix: FloatArray, rows: Int, columns: Int, row: Int, column: Int) -> Float

转置之后第 (row, column) 个元素 —— 也就是原矩阵的 (column, row)。

```text
example mat_transpose_at(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, 0, 1) => 3.0
example mat_transpose_at(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, 1, 0) => 2.0
example mat_transpose_at(floatarray_from_list([1.0, 2.0, 3.0, 4.0]), 2, 2, 1, 1) => 4.0
```

## fn identity_times_any() -> Bool

单位阵乘任意矩阵等于它自己：乘 0/1 不产生舍入。

```text
example identity_times_any() => true
```

## fn diagonal_times_diagonal() -> Bool

对角阵乘对角阵 = 对角线上逐元素相乘：diag(2,3,4) × diag(5,6,7) = diag(10,18,28)。

```text
example diagonal_times_diagonal() => true
```

## fn two_by_two_product() -> Bool

2×2 小整数乘：[[1,2],[3,4]] × [[5,6],[7,8]] = [[19,22],[43,50]]（BLAS 测试集的 SN 输入族）。

```text
example two_by_two_product() => true
```

## fn three_by_three_quarters() -> Bool

3×3、系数是 1/2 和 1/4：2 的幂作除数，binary64 里精确，结果每个元素 3 × 0.5 × 0.25 = 0.375。

```text
example three_by_three_quarters() => true
```

## fn not_commutative() -> Bool

矩阵乘不可交换：A·B 与 B·A 不同。

```text
example not_commutative() => true
```

## fn transpose_product() -> Bool

转置参与乘法：(A·B)ᵀ = Bᵀ·Aᵀ。

```text
example transpose_product() => true
```

## fn scale_is_linear() -> Bool

数乘可交换：k·(A·B) = (k·A)·B。

```text
example scale_is_linear() => true
```
