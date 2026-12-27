#pragma once

#include "parser.hpp"

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace prometheus {

struct Scope {
  std::size_t id;
  std::size_t parent;
  std::vector<std::size_t> bindings;
};

struct Binding {
  std::size_t id;
  std::u16string name;
  std::size_t scope;
  Node* declaration;
  std::vector<Node*> reads;
  std::vector<Node*> writes;
};

struct Resolution {
  std::vector<Scope> scopes;
  std::vector<Binding> bindings;
  std::size_t global_reads = 0;
  std::size_t global_writes = 0;
};

// Resolves lexical names in-place. Unbound global names retain the sentinel
// Node::binding_id; local declarations and references receive stable IDs.
Resolution resolve(Node& chunk);

}  // namespace prometheus
