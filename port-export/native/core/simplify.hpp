#pragma once

// Ports of the 07-opt sub-passes in src/flow.js module ap, which the 09-fmt driver runs through
// `ap.eliminate` (am) and `ap.Bs` (an). Both need a resolved chunk; callers detach the bindings
// afterwards. Dropped nodes stay alive until the pass returns, as the JavaScript keeps them
// reachable through the binding read lists and the facts table.

#include "js_ast.hpp"
#include "purity.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// src/flow.js ap.eliminate (am): removes dead local declarations and stores, pure expression
// statements and empty `do` blocks; turns a call assigned to dead targets into a call statement.
// Adds to `eliminated` the number of removed items. Returns the same count.
std::size_t eliminate_statements(JN& chunk, Facts& facts, std::size_t& eliminated);

// src/flow.js ap.Bs (an): `local a, b` followed by `a, b = values` (values that do not read a or b)
// becomes `local a, b = values`. Returns the number of merges.
std::size_t merge_declarations(JN& chunk);

// src/flow.js ap.ht (not the 09-fmt `parens` pass, which is ax.ht): unwraps a parenthesised name, index, literal, table or nested parentheses.
// Parentheses around calls and varargs stay (they truncate to one value). Returns the count.
std::size_t unwrap_plain_parens(JN& chunk);

// src/flow.js ap.at (module ap, exported to the gates as `__loops`): removes an explicit step of 1
// from numeric for loops. Returns the count.
std::size_t drop_unit_steps(JN& chunk);

// src/flow.js ap.as (module ap, exported to the gates as `__globals`): reads of `_ENV.name` become
// plain global names, unless some local of the chunk has the same spelling. Needs resolved
// bindings. Returns the count.
std::size_t rewrite_env_globals(JN& chunk);

}  // namespace js
}  // namespace prometheus
