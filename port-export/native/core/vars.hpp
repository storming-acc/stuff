#pragma once

// Port of src/flow.js 08-vars: renames every local, parameter and loop variable to a short
// deterministic name (p1, f1, v1, i/j/k/m/n, then i6, ...) that is not a keyword, not a global
// name and not already used. Globals are never renamed.

#include "js_ast.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <string>

namespace prometheus {
namespace js {

struct RenameCounts {
  std::size_t bindings = 0;  // src/flow.js rename.bindings
  std::size_t mentions = 0;  // src/flow.js rename.mentions
};

// Resolves the block itself (ctx.resolve() in the reference). Leaves the bindings detached.
RenameCounts rename_locals(JN& block);

// --- Shared with the 10-name driver (flow.js aq exports used by bd) ---

// flow.js aq.reserved (`k`): keywords, `self`, `_ENV` and every global name in the block.
std::set<S> reserved_names(JN& block);

// flow.js aq.categories (`o`): first-seen [binding, category] pairs (p/f/v/i).
std::vector<std::pair<Binding*, char>> categories(JN& block);

// flow.js aq.namer (`m`): the per-category counter allocator over a shared used-name set.
class Namer {
 public:
  explicit Namer(std::set<S>& used);
  S next(char category);

 private:
  std::set<S>* used_;
  std::map<char, std::size_t> counters_;
};

// flow.js aq.apply (`q`): apply the plan; returns how many Name nodes changed.
std::size_t apply_plan(JN& block, const std::map<const Binding*, S>& plan);

}  // namespace js
}  // namespace prometheus
