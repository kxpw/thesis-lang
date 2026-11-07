#pragma once

#include <string>
#include <vector>

namespace thesis {

// Shared builtin signatures: frontend validation and backend emission must agree.
struct CollectionBuiltin {
  std::string name;
  std::string type;
  int kind;
  char action;  // n: new, e: empty, w: write, r: read, q: query
  int op;
  int argc;
};

inline const CollectionBuiltin *collectionBuiltin(const std::string &name) {
  static const std::vector<CollectionBuiltin> builtins = [] {

    std::vector<CollectionBuiltin> out;
    const char *prefix[] = {"map", "set", "stack", "queue", "deque", "linked_list", "tree", "graph"};
    const char *types[] = {"Map", "Set", "Stack", "Queue", "Deque", "LinkedList", "Tree", "Graph"};
    for (int k = 0; k < 8; ++k) {
      auto add = [&](const char *suffix, char action, int op, int argc) {
        out.push_back({std::string(prefix[k]) + suffix, types[k], k, action, op, argc});
      };
      add("_new", 'n', 0, k == 0 ? 2 : 1);
      add("_empty", 'e', 0, k == 0 ? 2 : 1);
      add("_contains", 'q', 0, 2);
      if (k == 0) {
        add("_put", 'w', 0, 3);
        add("_get", 'r', 0, 3);
      } else if (k == 1 || k == 6 || k == 7) {
        add("_add", 'w', 0, 2);
      } else {
        add(k == 3 ? "_enqueue" : "_push", 'w', 0, 2);
        add("_get", 'r', 0, 3);
        add(k == 3 ? "_dequeue" : "_pop", 'r', k == 3 ? 2 : 1, 2);
      }
      if (k == 0 || k == 1 || k == 6 || k == 7) add("_remove", 'w', 2, 2);
      if (k == 4 || k == 5) {
        add("_push_front", 'w', 1, 2);
        add("_push_back", 'w', 0, 2);
        add("_pop_front", 'r', 2, 2);
        add("_pop_back", 'r', 1, 2);
      }
      if (k == 6) add("_get", 'r', 0, 3);
      if (k == 7) {
        add("_connect", 'w', 3, 3);
        add("_disconnect", 'w', 4, 3);
        add("_has_edge", 'q', 1, 3);
        add("_degree", 'q', 2, 2);
      }
    }
    return out;
  }();
  for (const auto &b : builtins) if (b.name == name) return &b;
  return nullptr;
}

inline bool isPathBuiltin(const std::string &name) {
  return name == "path_join" || name == "path_name";
}

inline bool isEnvBuiltin(const std::string &name) { return name == "env_get"; }

}  // namespace thesis
