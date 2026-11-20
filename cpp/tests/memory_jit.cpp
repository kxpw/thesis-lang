#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"

#include "thesis/emit.h"
#include "thesis/error.h"
#include "thesis/examples.h"
#include "thesis/jit.h"
#include "thesis/run.h"
#include "thesis/runtime_types_host.h"
#include "thesis/toolchain.h"
#include "thesis/types.h"

namespace fs = std::filesystem;
namespace {
int failures = 0, cases = 0;
std::string label;
void require(bool condition, const std::string &message) {
  if (!condition) { ++failures; std::fprintf(stderr, "FAIL %s: %s\n", label.c_str(), message.c_str()); }
}

const ThesisHeapTypeInfo dummyHeap{8, nullptr, nullptr, nullptr};
const ThesisHeapTypeInfo *const dummyEntries[]{&dummyHeap};
const ThesisModuleTypes dummyTypes{THESIS_MEMORY_ABI_VERSION, THESIS_FIRST_DYNAMIC_HEAP, 1, 0, dummyEntries};

struct Temp {
  fs::path root = fs::temp_directory_path();
  fs::path path;
  int previousFailures = failures;
  Temp() {
    for (int attempt = 0; attempt < 32; ++attempt) {
      path = root / fs::u8path(u8"thesis-memory-jit-回归-" + std::to_string(std::random_device{}()));
      if (fs::create_directory(path)) return;
    }
    throw std::runtime_error("cannot create Unicode JIT report directory");
  }
  ~Temp() {
    if (failures != previousFailures || std::uncaught_exceptions()) {
      std::fprintf(stderr, "JIT evidence retained: %s\n", path.u8string().c_str());
      return;
    }
    if (path.parent_path() != root || path.filename().u8string().rfind("thesis-memory-jit-", 0) != 0) return;
    std::error_code error;
    fs::remove_all(path, error);
  }
};

struct Unit {
  // Destruction order is intentional, including exceptions before ORC takes ownership.
  std::unique_ptr<llvm::LLVMContext> context = std::make_unique<llvm::LLVMContext>();
  std::unique_ptr<llvm::Module> module;
  size_t exampleCount = 0;
};
struct Shape {
  std::string first;
  bool listVisit = false, envVisit = false;
};

Unit compile(const std::string &source, const fs::path &report = {}, Shape *shape = nullptr) {
  auto compiled = thesis::compileFrontend(source, "memory-jit.ths");
  const auto examples = report.empty() ? std::vector<thesis::ExampleSpec>{} : thesis::collectExampleSpecs(compiled.program);
  const auto typed = thesis::inferTypes(compiled.program, true);
  Unit unit;
  unit.module = std::make_unique<llvm::Module>("memory-jit", *unit.context);
  unit.exampleCount = examples.size();
  thesis::emitProgram(compiled.program, typed, examples, *unit.module, report.u8string(), !report.empty());
  if (shape) {
    auto *first = unit.module->getNamedGlobal("__thesis_heap_256");
    auto *table = unit.module->getNamedGlobal("__thesis_heap_entries");
    auto *metadata = unit.module->getNamedGlobal("__thesis_heap_module");
    require(first && first->isConstant(), "each module starts its immutable dynamic heap entries at 256");
    require(table && llvm::cast<llvm::ArrayType>(table->getValueType())->getNumElements() >= 2,
            "List and capture layouts both have heap entries");
    if (metadata) {
      const auto *base = llvm::dyn_cast<llvm::ConstantInt>(metadata->getInitializer()->getAggregateElement(1u));
      require(base && base->getZExtValue() == THESIS_FIRST_DYNAMIC_HEAP, "module first_dynamic is 256");
    } else require(false, "generated module has ABI metadata");
    if (first) { llvm::raw_string_ostream output(shape->first); first->getInitializer()->printAsOperand(output, false); }
    for (const auto &function : *unit.module) {
      shape->listVisit = shape->listVisit || function.getName().starts_with("__thesis_list_visit_");
      shape->envVisit = shape->envVisit || function.getName().starts_with("__thesis_env_visit_");
    }
  }
  return unit;
}

void restored(int64_t objects, uint64_t bytes) {
  thesis_drain();
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes, "outer live object/byte baseline restored");
  const bool correct = thesis::getRuntimeTypes() == &dummyTypes;
  require(correct, "executor restored the old TLS ModuleTypes pointer");
  if (!correct) { thesis::setRuntimeTypes(&dummyTypes); return; }
  void *probe = thesis_alloc(256, 8);
  *static_cast<uint64_t *>(probe) = 0x1234;
  thesis_release(probe);
  require(thesis_live_objects() == objects && thesis_live_bytes() == bytes,
          "old-table dynamic 256 still allocates/drops its fixed 8-byte payload");
}

template<class F> void test(const char *name, F body) {
  ++cases; label = name;
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  try { body(); }
  catch (const thesis::ThesisError &error) { require(false, "unexpected ThesisError: " + error.message); }
  catch (const std::exception &error) { require(false, std::string("unexpected exception: ") + error.what()); }
  restored(objects, bytes);
}

struct Manual {
  bool getter = true, provider = true, nullGetter = false, entries = false, leak = false;
  uint32_t abi = 1, first = 256, count = 0, reserved = 0;
};
Unit manual(const Manual &options = {}) {
  Unit unit;
  unit.module = std::make_unique<llvm::Module>("manual-memory-abi", *unit.context);
  auto &context = *unit.context;
  auto *i8 = llvm::Type::getInt8Ty(context), *i32 = llvm::Type::getInt32Ty(context);
  auto *i64 = llvm::Type::getInt64Ty(context);
  auto *pointer = llvm::PointerType::getUnqual(context);
  auto *nil = llvm::ConstantPointerNull::get(pointer);
  auto integer = [&](uint32_t value) { return llvm::ConstantInt::get(i32, value); };
  if (options.getter) {
    llvm::Constant *entries = nil;
    if (options.entries) {
      auto *array = llvm::ArrayType::get(pointer, 1);
      entries = new llvm::GlobalVariable(*unit.module, array, true, llvm::GlobalValue::PrivateLinkage,
          llvm::ConstantArray::get(array, {nil}), "manual_entries");
    }
    auto *type = llvm::StructType::get(context, {i32, i32, i32, i32, pointer});
    auto *metadata = new llvm::GlobalVariable(*unit.module, type, true, llvm::GlobalValue::PrivateLinkage,
        llvm::ConstantStruct::get(type, {integer(options.abi), integer(options.first), integer(options.count),
          integer(options.reserved), entries}), "manual_types");
    auto *getter = llvm::Function::Create(llvm::FunctionType::get(pointer, {}, false),
        llvm::GlobalValue::ExternalLinkage, "__thesis_module_types", *unit.module);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(context, "entry", getter));
    out.CreateRet(options.nullGetter ? static_cast<llvm::Constant *>(nil) : metadata);
  }
  if (options.provider) {
    auto *provider = llvm::Function::Create(llvm::FunctionType::get(pointer, {i32}, false),
        llvm::GlobalValue::ExternalLinkage, "thesis_type_info", *unit.module);
    llvm::IRBuilder<> out(llvm::BasicBlock::Create(context, "entry", provider));
    out.CreateRet(nil);  // No module-specific allocation uses this synthetic provider.
  }
  // 入口的 C 形状是 `i32 @main(i32 argc, ptr argv)`（ROADMAP 2.2）：JIT 侧的
  // ABI 校验会拒绝无参的旧形状。
  auto *main = llvm::Function::Create(
      llvm::FunctionType::get(i32, {i32, pointer}, false),
      llvm::GlobalValue::ExternalLinkage, "main", *unit.module);
  llvm::IRBuilder<> out(llvm::BasicBlock::Create(context, "entry", main));
  if (options.leak) {
    auto allocate = unit.module->getOrInsertFunction("thesis_alloc", llvm::FunctionType::get(pointer, {i32, i64}, false));
    auto *text = out.CreateCall(allocate, {integer(THESIS_HEAP_TEXT), llvm::ConstantInt::get(i64, 10)});
    out.CreateStore(llvm::ConstantInt::get(i64, 1), text);
    out.CreateStore(llvm::ConstantInt::get(i8, 'x'), out.CreateGEP(i8, text, llvm::ConstantInt::get(i64, 8)));
    out.CreateStore(llvm::ConstantInt::get(i8, 0), out.CreateGEP(i8, text, llvm::ConstantInt::get(i64, 9)));
  }
  out.CreateRet(integer(0));
  return unit;
}

void rejected(const Manual &options) {
  auto unit = manual(options);
  thesis::JitSession session;
  bool caught = false;
  try { session.runModule(std::move(unit.context), std::move(unit.module)); }
  catch (const thesis::ThesisError &error) {
    caught = true;
    require(error.message.find("内存ABI") != std::string::npos, "ABI error is a clean ThesisError, not verifier/ORC failure");
    require(!session.lastError().empty(), "ABI rejection retains lastError");
  }
  require(caught, "invalid ABI is rejected");
}

Shape typedSession(const std::string &source, const fs::path &report, bool inspectListAndEnv = true) {
  const auto objects = thesis_live_objects();
  const auto bytes = thesis_live_bytes();
  Shape shape;
  auto unit = compile(source, report, inspectListAndEnv ? &shape : nullptr);
  if (!inspectListAndEnv) {
    auto *table = unit.module->getNamedGlobal("__thesis_heap_entries");
    auto *box = unit.module->getNamedGlobal("__thesis_heap_256");
    require(table && table->isConstant() && box && box->isConstant(),
            "recursive Box layout has a read-only dynamic heap table");
    require(table && llvm::cast<llvm::ArrayType>(table->getValueType())->getNumElements() >= 1,
            "recursive Box has at least one heap entry");
  }
  const auto expectedCount = unit.exampleCount;
  require(expectedCount == 2, "two concrete examples reach the typed driver");
  {
    thesis::JitSession session;
    require(session.runModule(std::move(unit.context), std::move(unit.module)) == 0, "JIT typed main succeeds");
    restored(objects, bytes);
    std::ifstream input(report, std::ios::binary);
    require(static_cast<bool>(input), "Unicode temporary result path was opened");
    const auto results = thesis::readExampleReport(input, expectedCount, true);
    require(results.size() == expectedCount, "strict v2 reader sees every example");
    for (const auto &result : results) {
      require(result.passed && result.leakChecked && result.memoryBalanced(), "typed result and per-case heap are balanced");
      require(result.objectsBefore == objects && result.objectsAfter == objects &&
              result.bytesBefore == bytes && result.bytesAfter == bytes,
              "reported baselines include the dormant old-domain object; statistics are not hardcoded zero");
    }
  }
  restored(objects, bytes);  // Must remain restored after LLJIT and its read-only table are gone.
  return shape;
}

const char *integerSource = R"ths(fn integer_values(n: Int) -> List<Int>
  intent "JIT local capture layout and integer List use this module's table."
  example integer_values(3) => [3, 4]
  example integer_values(0) => [0, 1]
  let bias = n
  let apply = |value: Int| → value + bias
  otherwise → [apply(0), apply(1)]
)ths";
const char *textSource = R"ths(fn pick(words: List<Text>, index: Int, word: Text) -> Text
  intent "Read a captured word; a missing index uses the caller's word."
  otherwise → match list_get(words, index)
    Option.Some(value) → value
    Option.None → word
fn text_values(word: Text) -> List<Option<Text>>
  intent "A second Session reuses dynamic IDs with reference-bearing layouts."
  example text_values("x") => [Some("x!"), None]
  example text_values("你好") => [Some("你好!"), None]
  let words = [word, word + "!"]
  let saved: Option<List<Text>> = Some(words)
  let choose = |index: Int| → pick(words, index, word)
  otherwise → [Some(choose(1)), None]
)ths";

void allTests(const std::string &self) {
  Temp temp;
  Shape integers, texts;
  test("integer List and scalar Env session", [&] {
    integers = typedSession(integerSource, temp.path / fs::u8path(u8"结果-整数.bin"));
    require(!integers.listVisit && !integers.envVisit, "first module has trivial integer elements/captures");
  });
  test("text List and reference Env independent session", [&] {
    texts = typedSession(textSource, temp.path / fs::u8path(u8"结果-文本.bin"));
    require(texts.listVisit && texts.envVisit, "second module needs both List and Env child visitors");
    require(!integers.first.empty() && integers.first != texts.first, "dynamic ID 256 describes different layouts in the two sessions");
  });
  test("recursive boxed fields retain and drop in a JIT domain", [&] {
    typedSession(R"ths(enum JitTree
  Leaf(word: Text)
  Pair(left: JitTree, right: JitTree)
fn recursive_value(n: Int) -> JitTree
  intent "Recursive boxed values use this JIT module's type table."
  example recursive_value(1) => JitTree.Pair(JitTree.Leaf("1"), JitTree.Leaf("2"))
  example recursive_value(4) => JitTree.Pair(JitTree.Leaf("4"), JitTree.Leaf("5"))
  otherwise → JitTree.Pair(JitTree.Leaf(text_from_int(n)), JitTree.Leaf(text_from_int(n + 1)))
)ths", temp.path / fs::u8path(u8"结果-递归.bin"), false);
  });
  test("Float conversions and scalar captures execute through JIT", [&] {
    const auto shape = typedSession(R"ths(fn floating_values(number: Float) -> List<Option<Float>>
  intent "Float scalar captures, text conversions and Option payloads use a consistent JIT ABI."
  example floating_values(1.5) => [Some(1.5), Some(2.5)]
  example floating_values(-2.5) => [Some(-2.5), Some(-1.5)]
  let bias = number
  let add = |step: Float| → bias + step
  let text = text_from_float(number)
  otherwise → [text_to_float(text), Some(add(1.0))]
)ths", temp.path / fs::u8path(u8"结果-浮点.bin"));
    require(!shape.listVisit && !shape.envVisit, "Float payloads and captures generate no RC visitors");
  });
  test("nested tasks inherit JIT heap types while sharing typed results", [&] {
    typedSession(R"ths(fn leaf(word: Text) -> List<Text>
  intent "Allocate a dynamic List in a task."
  otherwise → [word + "!"]
fn branch(word: Text) -> List<Text>
  intent "An inner task inherits the caller's descriptor table."
  let child = spawn leaf(word)
  otherwise → join(child)
fn dispatch(word: Text) -> List<Text>
  intent "The owning JIT session waits for nested tasks before unloading."
  example dispatch("abc") => ["abc!"]
  example dispatch("你好") => ["你好!"]
  let root = spawn branch(word)
  otherwise → join(root)
)ths", temp.path / fs::u8path(u8"结果-任务.bin"), false);
  });
  test("same Session rejects a second module", [] {
    thesis::JitSession session;
    auto first = manual();
    require(session.runModule(std::move(first.context), std::move(first.module)) == 0, "synthetic valid module runs");
    auto second = manual();
    bool caught = false;
    try { session.runModule(std::move(second.context), std::move(second.module)); }
    catch (const thesis::ThesisError &error) {
      caught = true;
      require(error.message.find("只支持一个闭合程序模块") != std::string::npos, "second-module rejection is explicit");
    }
    require(caught, "session never mixes type index domains");
  });
  const std::vector<std::pair<const char *, Manual>> invalid = {
      {"old module missing getter", [] { Manual x; x.getter = false; return x; }()},
      {"missing provider", [] { Manual x; x.provider = false; return x; }()},
      {"null getter result", [] { Manual x; x.nullGetter = true; return x; }()},
      {"wrong ABI version", [] { Manual x; x.abi = 2; return x; }()},
      {"wrong first dynamic index", [] { Manual x; x.first = 255; return x; }()},
      {"nonzero reserved field", [] { Manual x; x.reserved = 1; return x; }()},
      {"nonzero count with null entries", [] { Manual x; x.count = 1; return x; }()},
      {"overflowing dynamic count", [] { Manual x; x.count = std::numeric_limits<uint32_t>::max(); x.entries = true; return x; }()}};
  for (const auto &item : invalid) test(item.first, [&] { rejected(item.second); });
  for (const auto &source : {
      "fn main() -> Text\n  intent \"Discard an owned Text result.\"\n  otherwise → \"owned\" + \" text\"\n",
      "fn main() -> List<Text>\n  intent \"Discard an owned List and its Text children.\"\n  otherwise → [\"a\" + \"b\", \"c\" + \"d\"]\n",
      "fn main() -> Fn<Int> -> Int\n  intent \"Discard an owned closure environment.\"\n  let bias = 7\n  otherwise → |value: Int| → value + bias\n"}) {
    test("C wrapper drops managed user main return", [&] {
      auto unit = compile(source);
      thesis::JitSession session;
      require(session.runModule(std::move(unit.context), std::move(unit.module)) == 0, "managed-return main succeeds and drops its result");
    });
  }
  test("a real leaked JIT object fails fast before unloading glue", [&] {
    const auto result = thesis::captureProcess(self, {"--leaking-module"});
    require(result.code != 0 && result.stderrText.find("thesis JIT memory domain leaked") != std::string::npos,
            "leaking domain aborts with its diagnostic rather than returning a dangling dispatcher");
  });
}
}  // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string(argv[1]) == "--leaking-module") {
    try {
      Manual options; options.leak = true;
      auto unit = manual(options);
      thesis::JitSession session;
      return session.runModule(std::move(unit.context), std::move(unit.module));
    } catch (const thesis::ThesisError &error) {
      std::fprintf(stderr, "%s\n", error.message.c_str());
      return 2;
    }
  }
  if (argc != 1) return 2;
  const auto originalObjects = thesis_live_objects();
  const auto originalBytes = thesis_live_bytes();
  const auto *previous = thesis::setRuntimeTypes(&dummyTypes);
  void *sentinel = thesis_alloc(256, 8);
  *static_cast<uint64_t *>(sentinel) = 0x5678;  // Dormant old-domain allocation, never passed to a JIT module.
  try { allTests(fs::absolute(argv[0]).string()); }
  catch (const std::exception &error) { label = "test setup"; require(false, error.what()); }
  thesis::setRuntimeTypes(&dummyTypes);
  thesis_release(sentinel);
  thesis_drain();
  thesis::setRuntimeTypes(previous);
  require(thesis_live_objects() == originalObjects && thesis_live_bytes() == originalBytes, "test process restores its original heap baseline");
  std::printf("JIT memory: %d cases, %d failures\n", cases, failures);
  return failures ? 1 : 0;
}
