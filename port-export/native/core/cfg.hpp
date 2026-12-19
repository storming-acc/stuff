#pragma once

#include "parser.hpp"

#include <cstddef>
#include <vector>

namespace prometheus {

struct BasicBlock {
  std::size_t id;
  Node* statement;
  bool condition;
  std::size_t true_successor = 0;
  std::vector<std::size_t> successors;
  std::vector<std::size_t> predecessors;
};

struct ControlFlowGraph {
  std::vector<BasicBlock> blocks;
  std::size_t entry;
  std::size_t exit;
  std::vector<bool> reachable;
};

// Builds an intraprocedural CFG for a chunk/block or a function expression.
// Conditions and loop headers have explicit branch edges; each ordinary
// statement is represented as one block. Nested function bodies are separate.
ControlFlowGraph build_cfg(Node& root);

}  // namespace prometheus
