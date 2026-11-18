#pragma once

#include <string>
#include <vector>

namespace thesis {

struct CollectionBuiltin {
  std::string name;
  std::string type;
  int kind;  // 0 Map, 1 Set
  char action;  // n constructor (zero args, or legacy samples), w pure update, r read, q query
  int op;
  int argc;
};

/// 集合内建的**唯一名单**。`builtinNames()` 和 `collectionBuiltin()` 都读这一张，
/// 加一个集合内建只要改这里（`docs/stdlib/builtins.json` 的覆盖门会提醒补文档）。
inline const std::vector<CollectionBuiltin> &collectionBuiltins() {
  static const std::vector<CollectionBuiltin> builtins = {
      {"map_new", "Map", 0, 'n', 0, 0},
      {"map_put", "Map", 0, 'w', 0, 3},
      {"map_remove", "Map", 0, 'w', 2, 2},
      {"map_has", "Map", 0, 'q', 0, 2},
      {"map_get", "Map", 0, 'r', 0, 2},
      {"set_new", "Set", 1, 'n', 0, 0},
      {"set_add", "Set", 1, 'w', 0, 2},
      {"set_remove", "Set", 1, 'w', 2, 2},
      {"set_has", "Set", 1, 'q', 0, 2}};
  return builtins;
}

inline const CollectionBuiltin *collectionBuiltin(const std::string &name) {
  for (const auto &builtin : collectionBuiltins()) if (builtin.name == name) return &builtin;
  return nullptr;
}

/// 只读：给标准库参考的覆盖门用（见 `tests/stdlib_docs.cpp`）。
inline std::vector<std::string> collectionBuiltinNames() {
  std::vector<std::string> names;
  for (const auto &builtin : collectionBuiltins()) names.push_back(builtin.name);
  return names;
}

inline bool isCollectionUpdate(const std::string &name) {
  const auto *builtin = collectionBuiltin(name);
  return (builtin && builtin->action == 'w') || name == "list_append" || name == "list_set";
}
inline bool removedCollectionType(const std::string &name) {
  return name == "Stack" || name == "Queue" || name == "Deque" ||
      name == "LinkedList" || name == "Tree" || name == "Graph";
}
inline bool removedCollectionBuiltin(const std::string &name) {
  for (const char *prefix : {"stack_", "queue_", "deque_", "linked_list_", "tree_", "graph_"})
    if (name.rfind(prefix, 0) == 0) return true;
  return name == "map_empty" || name == "set_empty" || name == "map_contains" || name == "set_contains";
}
inline bool isPathBuiltin(const std::string &name) { return name == "path_join" || name == "path_name"; }
inline bool isEnvBuiltin(const std::string &name) { return name == "env_get"; }

}  // namespace thesis
