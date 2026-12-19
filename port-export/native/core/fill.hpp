#pragma once

// Port of src/flow.js 09-fmt sub-pass `filled` (module `au`, `fill` = `aj`): a bare `local x`
// followed by a single store `x = value` (the next mention of x in the block) becomes
// `local x = value` at the declaration, when the value is quiet, its names are visible at the
// declaration, and the statements in between are harmless and do not assign those names.
// Requires a resolved chunk; the caller detaches the bindings afterwards. The reference's label
// check is not ported (no labels natively).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of declarations that were filled.
std::size_t fill_declarations(JN& chunk);

}  // namespace js
}  // namespace prometheus
