#pragma once

// The fold half of the 03-str pass: flow.js `bb` (driver) with `aa` (foldStatement and `ba`).
// Runs the decoder evaluator over the chunk's statements, folds the indexes and calls that it can
// determine, then sweeps the chunk for cached indexes. The prelude removal (flow.js `ai`) is not
// ported yet, so the notes and bumps report only the folds.

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "js_ast.hpp"

namespace prometheus {
namespace strpass {

struct PassReport {
  std::vector<std::pair<std::string, long>> notes;  // flow.js note(message, count)
  std::vector<std::pair<std::string, long>> bumps;  // flow.js bump(name, count)
};

// `resolve` re-runs the resolver on the chunk (flow.js a.resolve()). The chunk must be resolved
// when the pass starts, and the caller keeps every resolution alive while the pass runs.
PassReport run_pass(js::JN& chunk, const std::function<void()>& resolve);

}  // namespace strpass
}  // namespace prometheus
