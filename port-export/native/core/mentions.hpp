#pragma once

// Mention index of a block (src/flow.js module au, `r` and `t`): every Name that refers to a
// binding, grouped by the index of the statement it sits in.

#include "js_ast.hpp"

#include <cstddef>
#include <map>
#include <vector>

namespace prometheus {
namespace js {

struct Mention {
  std::size_t at;               // statement index in the block
  std::vector<JN*> nodes;       // the Name nodes of this binding in that statement, in walk order
};
using Mentions = std::map<const Binding*, std::vector<Mention>>;

// src/flow.js au.r(block, skipFunctions): with `skip_functions`, Function subtrees are not entered.
Mentions mentions_of(JN& block, bool skip_functions = false);

// src/flow.js au.t: the first mention of the binding in a statement after `after`, or null.
const Mention* next_mention(const Mentions& mentions, const Binding* binding, std::size_t after);

}  // namespace js
}  // namespace prometheus
