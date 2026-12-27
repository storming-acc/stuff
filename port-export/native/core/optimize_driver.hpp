#pragma once

// Port of src/flow.js 07-opt `au.run` (flow.js 9989–10042): up to 24 rounds of the simplifier
// steps, then the loop pass and a final resolve. Each step follows the reference order and its
// resolution points. The stats fields are the reference's `b` counters.

#include "cleanup.hpp"
#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

struct OptimizeStats {
  std::size_t eliminated = 0;
  std::size_t merged = 0;
  std::size_t parens = 0;
  std::size_t idioms = 0;
  std::size_t propagated = 0;
  std::size_t loops = 0;
  std::size_t globals = 0;
  std::size_t stores = 0;
  std::size_t decided = 0;
  std::size_t unwanted = 0;
  std::size_t fold_count = 0;  // the reference's `fold.count` stat (02-fold run), used for the exit test
};

// Runs the 07-opt driver over the chunk. The chunk is detached (no bindings) when this returns.
// `cleanup`, when given, receives the summed 05-if counters from the driver's internal ac.run
// calls (the reference notes them under the 07-opt step).
void optimize_chunk(JN& chunk, OptimizeStats& stats, CleanupCounts* cleanup = nullptr);

}  // namespace js
}  // namespace prometheus
