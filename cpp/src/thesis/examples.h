#pragma once

#include <cstdint>
#include <istream>
#include <string>
#include <vector>

#include "thesis/ast.h"

namespace thesis {

// A single identity and ordering for checking, emitting and reporting examples.
// Pointers refer to original AST nodes, whose inferred concrete types are used by
// the test driver. Collect before inference; specialization appends declarations.
struct ExampleSpec {
  const Expr *call = nullptr;
  const Expr *expected = nullptr;
  const FnDecl *owner = nullptr;
};

std::vector<ExampleSpec> collectExampleSpecs(const Program &program);

struct ExampleResult {
  bool passed = false;
  std::string expected;
  std::string actual;
  bool leakChecked = false;
  int64_t objectsBefore = 0;
  int64_t objectsAfter = 0;
  uint64_t bytesBefore = 0;
  uint64_t bytesAfter = 0;
  bool memoryBalanced() const {
    return !leakChecked || (objectsBefore == objectsAfter && bytesBefore == bytesAfter);
  }
};

struct ExampleRun {
  std::vector<ExampleResult> results;
  std::string stdoutText;
  std::string stderrText;
};

// Strict binary length framing; display text never decides whether a case passes.
std::vector<ExampleResult> readExampleReport(std::istream &input, size_t expectedCount,
                                            bool requireLeakCheck = false);

}  // namespace thesis
