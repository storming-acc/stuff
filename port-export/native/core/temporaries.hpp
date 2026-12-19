#pragma once

// Port of src/flow.js 09-fmt sub-pass `temporaries` (module `at`, `Ws` = `an`): a local that is
// set once and read exactly once, by the next statement that is not an empty `do end`, is
// substituted into that read and its declaration becomes an empty `do end`. Requires a resolved
// chunk; the caller detaches the bindings afterwards.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of statements that were moved into their single use.
std::size_t temporaries(JN& chunk);

}  // namespace js
}  // namespace prometheus
