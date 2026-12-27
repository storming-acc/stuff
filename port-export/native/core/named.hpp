#pragma once

// Port of src/flow.js 09-fmt sub-pass `named` (module `av`, function `ei`): an immediately
// called function literal, `(function(...) ... end)(...)`, becomes a local function declared
// just before the statement that holds the call, when every name the function uses is still
// visible there. Requires a resolved chunk and leaves it with the bindings detached. The
// caller re-resolves after a non-zero result, as the driver does.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of local function declarations inserted.
std::size_t hoist_named_functions(JN& chunk);

}  // namespace js
}  // namespace prometheus
