#pragma once

// Port of src/flow.js 07-opt module `al` (the stores step of `au`, exports `Os` and `Ts`). This file
// holds `Ts` (the nil-store step, `nilStores` in the driver): inside each block, `x = nil` for a
// local that is still uninitialised (declared with no value and not written since) is dropped; a
// multi-target assignment keeps its other targets. Requires a resolved chunk; the caller
// re-resolves. Returns the number of removed targets.

#include "js_ast.hpp"

#include <cstddef>

namespace prometheus {
namespace js {

std::size_t drop_nil_stores(JN& chunk);

// src/flow.js al `ac` (discharge): an assignment whose targets are all locals nothing reads, with a
// single call value (unparenthesised), becomes a call statement. Returns the number of rewrites.
std::size_t discharge_calls(JN& chunk);

// src/flow.js al `v` (Os, dead-store elimination): inside each block, an assignment whose targets
// are overwritten before any read (and not across a control or unknown-call barrier) loses the dead
// targets; a pure value is dropped, a call value becomes a call statement. The write summary and
// the purity facts are built once, on the first block that qualifies, as the reference does.
std::size_t dead_stores(JN& chunk);

}  // namespace js
}  // namespace prometheus
