#pragma once

// Port of src/flow.js 11-scope (driver `bf`) and of its helper module `be` (survey, fit and the
// block splitter used by 09-fmt/10-name). Blocks that keep more live locals than the limit are
// split: long-lived locals are hoisted into one declaration and the statements between their
// uses are wrapped in `do ... end`, so the scopes that Lua 5.1 limits (200 locals) fit.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Live-local budget of the reference (`LIMIT` in module `be`).
constexpr std::size_t kScopeLocalLimit = 180;

// Resolves the chunk, narrows its scopes until every survey peak fits, and returns the number of
// blocks that were rewritten (the `scope.narrowed` counter). Leaves the bindings detached.
std::size_t narrow_scopes(JN& chunk);

}  // namespace js
}  // namespace prometheus
