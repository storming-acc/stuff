#pragma once

#include "parser.hpp"

#include <cstddef>

namespace prometheus {

struct OptimizationStats {
  std::size_t folded_expressions = 0;
  std::size_t removed_branches = 0;
  std::size_t removed_loops = 0;
};

// Performs safe, local constant folding and removes provably dead branches.
// It does not execute user calls, infer runtime globals, or rewrite names.
OptimizationStats optimize(Node& root);

}  // namespace prometheus
