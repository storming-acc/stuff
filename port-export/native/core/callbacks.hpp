#pragma once

// Port of src/flow.js 09-fmt sub-pass `callbacks` (module `ba`, `li` = `r`): a local function (or a
// local bound to a function value) that is used exactly once, directly in a later statement of its
// block, is inlined at that use. The declaration becomes an empty `do end`. The use must not sit in
// a nested block, a loop statement, an operator, an index, or a callee position, and the function's
// free names must be safe to move (a local declared once, or a global never declared). Requires a
// resolved chunk; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of functions inlined (src/flow.js `r` return value).
std::size_t inline_callbacks(JN& chunk);

}  // namespace js
}  // namespace prometheus
