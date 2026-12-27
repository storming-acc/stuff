#pragma once

// Port of src/flow.js 09-fmt sub-pass `unwanted` (module `ao`, export `dt` = `r`): removes the
// statements whose effects nothing live reads. Liveness starts from the seeds (statements with
// side effects, non-tail returns, break/continue, writes through impure targets) and grows through
// the locals each live statement reads, the statements that write or mutate those locals, the
// enclosing statements of live blocks, and the tail returns of function bodies. Requires a resolved
// chunk and the purity facts; the caller detaches the bindings afterwards.

#include "js_ast.hpp"
#include "purity.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

// Removes the dead statements from every block of `chunk` (a Block) and returns how many were
// removed (src/flow.js `r` return value).
std::size_t remove_unwanted(JN& chunk, Facts& facts);

}  // namespace js
}  // namespace prometheus
