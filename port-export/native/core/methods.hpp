#pragma once

// Ports of two 09-fmt sub-passes in src/flow.js module `au`:
//  - `assigned` (`ao`, exported `Js`): `name = function ... end` with a plain identifier target
//    becomes `function name ... end` in place.
//  - `methods` (`au`, exported `Qs`): `T.key = function(p, ...) ... end` with a plain identifier key
//    becomes `function T.key(...)` and, when `key` is called with a colon somewhere in the chunk
//    and the body does not spell `self`, `function T:key(...)` with the first parameter renamed to
//    `self` (the parameter's uses too).
// Neither needs resolution to produce its output, but both read bindings (methods renames them),
// so the driver's resolution applies; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of statements rewritten (src/flow.js `ao` return value).
std::size_t assign_function_statements(JN& chunk);

// Returns the number of statements rewritten (src/flow.js `au` return value).
std::size_t method_functions(JN& chunk);

}  // namespace js
}  // namespace prometheus
