#pragma once

// Ports of src/flow.js 05-if: removes integrity guards, constant branches, dead loops,
// watermark statements and unreachable statements. Helper predicates follow the reference's
// `y` module (diverges, zn, bare) and the binding-aware guard test.

#include "js_ast.hpp"

#include <cstddef>
#include <string>

namespace prometheus {
namespace js {

struct CleanupCounts {
  std::size_t guards = 0;
  std::size_t constants = 0;
  std::size_t loops = 0;
  std::size_t watermarks = 0;
  std::size_t unreachable = 0;
};

// src/flow.js 05-if run(). The block must be resolved (scope.hpp) before each iteration; the
// pass re-resolves itself, as the reference does through ctx.resolve().
CleanupCounts cleanup_if(JN& block);

}  // namespace js
}  // namespace prometheus
