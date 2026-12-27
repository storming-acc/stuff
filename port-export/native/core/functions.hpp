#pragma once

// Ports of two 09-fmt sub-passes in src/flow.js module `au`:
//  - `recursions` (`am`, exported `Xs`): `local f` followed by `f = function ... end`, where every
//    use of f other than the assignment target is inside the function body and nothing in between
//    spells f, becomes `local function f ... end` at the assignment.
//  - `functions` (`an`, exported `Zs`): `local f = function ... end` whose body does not spell f
//    becomes `local function f ... end` in place.
// Both require a resolved chunk; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of declarations that were rewritten (src/flow.js `am` return value).
std::size_t recursive_functions(JN& chunk);

// Returns the number of declarations that were rewritten (src/flow.js `an` return value).
std::size_t named_function_statements(JN& chunk);

}  // namespace js
}  // namespace prometheus
