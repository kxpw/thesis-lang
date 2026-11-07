#pragma once

namespace thesis {
// Parsed into ordinary generic declarations; specialization uses generics_impl.inc.
inline const char *iteratorLibrary() {
  return R"THS(fn next<T>(it: Iterator<T>) -> Option<T>
  intent "Advance the shared snapshot cursor safely"
  otherwise → _iterator_next(it)
fn collect<T>(it: Iterator<T>) -> List<T>
  intent "Read remaining values without advancing"
  otherwise → _iterator_collect(it)
fn map<T, U>(it: Iterator<T>, f: Fn<T> -> U) -> Iterator<U>
  intent "Map the remaining snapshot eagerly"
  let output: List<U> = []
  for item in collect(it)
    output = list_append(output, f(item))
  otherwise → iter(output)
fn filter<T>(it: Iterator<T>, predicate: Fn<T> -> Bool) -> Iterator<T>
  intent "Keep matching values in snapshot order"
  let output: List<T> = []
  for item in collect(it)
    output = when predicate(item) → list_append(output, item) otherwise → output
  otherwise → iter(output)
fn fold<T, A>(it: Iterator<T>, initial: A, f: Fn<A, T> -> A) -> A
  intent "Fold the remaining snapshot from left to right"
  let accumulator = initial
  for item in collect(it)
    accumulator = f(accumulator, item)
  otherwise → accumulator
)THS";
}
}  // namespace thesis
