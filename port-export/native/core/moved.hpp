#pragma once

// Port of src/flow.js 09-fmt sub-pass `moved` (module `au`, `slide` = `aa`): a bare `local x` slides
// down to just before the next statement in its block that mentions x, when the statements in
// between do not use the name x at all (by spelling, the reference's `al` check). Each moved
// declaration is inserted as a new bare `local` in front of that statement; the old declaration
// drops the name. Requires a resolved chunk; the caller detaches the bindings afterwards. The
// reference's label check is not ported (no labels natively).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of declarations that were moved (src/flow.js `aa` return value).
std::size_t slide_declarations(JN& chunk);

}  // namespace js
}  // namespace prometheus
