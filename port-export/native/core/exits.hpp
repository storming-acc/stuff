#pragma once

// Ports of the 09-fmt sub-passes of src/flow.js module `ax` (returns, otherwise, guards, branches,
// parens, blocks). Each takes a resolved chunk body block, rewrites it in place, and returns the
// number of rewrites (the value the JavaScript sub-pass returns). The JavaScript walk enters a node
// before its children, so each pass here does the same (pre-order).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// src/flow.js `ri`: drops a trailing `return` with no values from the chunk and each function body.
std::size_t drop_trailing_returns(JN& chunk);

// src/flow.js `si`: drops an empty `else` block.
std::size_t drop_empty_else(JN& chunk);

// src/flow.js `ti`: `if c then <exit> else <block> end` moves the else statements after the if.
std::size_t guard_else_blocks(JN& chunk);

// src/flow.js `ii`: `else if ... end` (the only statement of the else) becomes an elseif chain.
std::size_t flatten_else_if(JN& chunk);

// src/flow.js `ht`: unwraps parentheses where the value is kept (single values only, the last
// multi-value expression keeps its parentheses).
std::size_t unwrap_parens(JN& chunk);

// src/flow.js `flatten`: splices a `do ... end` block without local declarations into its parent.
std::size_t flatten_do_blocks(JN& chunk);

}  // namespace js
}  // namespace prometheus
