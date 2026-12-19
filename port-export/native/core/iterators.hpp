#pragma once

// Ports of two 09-fmt sub-passes in src/flow.js module `az`:
//  - `iterators` (`az.v`, exported `oi`): `local a, b = pairs(t)` directly followed by
//    `for k, v in ...` whose explist reads each loop variable once, in order, moves the call into the
//    loop explist. The call must match the iterator's padding (ipairs, pairs, gmatch, gfind, lines,
//    or one of the standard tables' functions with a global callee), or have exactly three values.
//  - `tests` (`az.z`, exported `ui`): `while <truthy> do if c then ... else break end end` becomes
//    `while c do ... end`, and `if c then break else ... end` becomes `while not c do ... end`.
// Both need a resolved chunk; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of loops rewritten (src/flow.js `v` return value).
std::size_t iterator_loops(JN& chunk);

// Returns the number of loops rewritten (src/flow.js `z` return value).
std::size_t negated_loop_tests(JN& chunk);

}  // namespace js
}  // namespace prometheus
