#pragma once

// Port of src/flow.js 09-fmt sub-pass `copies` (module `at`, `propagate` = `ag`): a read of a
// local that was initialised or assigned from another local is replaced by that other local
// when the copy is provably unchanged at every read. Requires a resolved chunk; the caller
// detaches the bindings afterwards. The reference's label barrier is not ported (no labels in
// the native AST).

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Returns the number of rewritten names.
std::size_t propagate_copies(JN& chunk);

}  // namespace js
}  // namespace prometheus
