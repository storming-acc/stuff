#pragma once

// Port of src/flow.js 09-fmt sub-pass `declarations` (module `au`, `sink` = `w`): a bare
// `local x` whose next mention in the same block is the single assignment `x = ...` (the only
// mention in that statement) becomes a `local x = ...` declaration at the assignment's position.
// Requires a resolved chunk; the caller detaches the bindings afterwards. The reference's label
// check is not ported (the native AST has no labels).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of names that were sunk into an assignment.
std::size_t sink_declarations(JN& chunk);

}  // namespace js
}  // namespace prometheus
