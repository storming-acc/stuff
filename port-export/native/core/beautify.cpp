#include "beautify.hpp"

#include "callbacks.hpp"
#include "copies.hpp"
#include "declarations.hpp"
#include "exits.hpp"
#include "fill.hpp"
#include "functions.hpp"
#include "husks.hpp"
#include "idioms.hpp"
#include "iterators.hpp"
#include "methods.hpp"
#include "moved.hpp"
#include "named.hpp"
#include "passes.hpp"
#include "predicates.hpp"
#include "pushed.hpp"
#include "scope.hpp"
#include "services.hpp"
#include "simplify.hpp"
#include "temporaries.hpp"
#include "tuples.hpp"
#include "unwanted.hpp"
#include "purity.hpp"

#include <cstddef>

namespace prometheus {
namespace js {
namespace {

// src/flow.js bb: `r` (the round-end group) and `s` (the round loop).
constexpr std::size_t kRounds = 8;  // src/flow.js p

using Pass = std::size_t (*)(JN&);

// The sub-passes in the reference order (flow.js bb.PASSES, without jumps and tails).
const Pass kPasses[] = {
    hoist_named_functions,      // named       av.ei
    unpack_tuples,              // tuples      aw.ni
    gather_services,            // services    ar.gather
    propagate_copies,           // copies      at.propagate
    temporaries,                // temporaries at.Ws
    sink_declarations,          // declarations au.sink
    fill_declarations,          // filled      au.aj
    push_declarations,          // pushed      au.af
    slide_declarations,         // moved       au.aa
    drop_husks,                 // husks       au.ak
    named_function_statements,  // functions   au.an
    recursive_functions,        // recursions  au.am
    assign_function_statements, // assigned    au.ao
    method_functions,           // methods     au.au
    inline_callbacks,           // callbacks   ba.li
    iterator_loops,             // iterators   az.oi
    negated_loop_tests,         // tests       az.ui
    drop_trailing_returns,      // returns     ax.ri
    drop_empty_else,            // otherwise   ax.si
    guard_else_blocks,          // guards      ax.ti
    flatten_else_if,            // branches    ax.ii
    unwrap_parens,              // parens      ax.ht
    flatten_do_blocks,          // blocks      ax.flatten
};

// Re-resolves the chunk. The previous bindings are detached first so no node keeps a dangling pointer.
void refresh(JN& chunk, Resolution& resolution) {
  detach_bindings(chunk);
  resolution = resolve(chunk);
}

// src/flow.js bb.r: the round-end group. Each step re-resolves when it changed something.
std::size_t round_end(JN& chunk, Resolution& resolution) {
  std::size_t total = 0;
  const std::size_t idioms = run_idioms(chunk);
  if (idioms) refresh(chunk, resolution);
  std::size_t eliminated = 0;
  {
    Facts facts(chunk);
    std::size_t removed = 0;
    eliminated = eliminate_statements(chunk, facts, removed);
  }
  if (eliminated) refresh(chunk, resolution);
  std::size_t unwanted = 0;
  {
    Facts facts(chunk);
    unwanted = remove_unwanted(chunk, facts);
  }
  if (unwanted) refresh(chunk, resolution);
  const std::size_t merged = merge_declarations(chunk);
  if (merged) refresh(chunk, resolution);
  total = idioms + eliminated + unwanted + merged;
  return total;
}

}  // namespace

std::size_t beautify(JN& chunk, std::vector<std::size_t>* per_pass) {
  Resolution resolution;
  std::size_t total = 0;
  if (per_pass) per_pass->assign(std::size(kPasses), 0);
  refresh(chunk, resolution);
  for (std::size_t round = 0; round < kRounds; ++round) {
    std::size_t changed = 0;
    for (std::size_t index = 0; index < std::size(kPasses); ++index) {
      const std::size_t n = kPasses[index](chunk);
      if (n) {
        changed += n;
        if (per_pass) (*per_pass)[index] += n;
        refresh(chunk, resolution);
      }
    }
    changed += round_end(chunk, resolution);
    total += changed;
    if (!changed) break;
  }
  detach_bindings(chunk);
  return total;
}

const std::vector<std::string>& beautify_pass_keys() {
  static const std::vector<std::string>* keys = [] {
    return new std::vector<std::string>{
        "named", "tuples", "services", "copies", "temporaries", "declarations", "filled",
        "pushed", "moved", "husks", "functions", "recursions", "assigned", "methods",
        "callbacks", "iterators", "tests", "returns", "otherwise", "guards", "branches",
        "parens", "blocks"};
  }();
  return *keys;
}

}  // namespace js
}  // namespace prometheus
