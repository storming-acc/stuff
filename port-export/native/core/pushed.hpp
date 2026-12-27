#pragma once

// Port of src/flow.js 09-fmt sub-pass `pushed` (module `au`, `Hs` = `af`): a bare `local x` in a
// block moves down into the nested block that holds its only use. The move happens when every
// mention of x is inside that nested block (not inside a function), and the first mention is the
// single assignment `x = ...` with x as its only target. A new bare `local x` is inserted before
// that assignment, and the old declaration drops the name. Requires a resolved chunk; the caller
// detaches the bindings afterwards. The reference's label check is not ported (no labels natively).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of declarations that were pushed (src/flow.js `af` return value).
std::size_t push_declarations(JN& chunk);

}  // namespace js
}  // namespace prometheus
