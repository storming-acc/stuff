#pragma once

// Shared visibility rule of the 09-fmt sub-passes (src/flow.js module `at`, `on` = `r`): whether a
// read sees the declaration of a binding from its own position in the statement layout.

#include "js_ast.hpp"
#include "positions.hpp"

namespace prometheus {
namespace js {

// `read` is in the scope of the binding's declaration: after a `local`, from a `local function`
// on, or inside a function whose parameter is the binding.
bool sees_declaration(const Positions& positions, const Binding* binding, const JN* read);

}  // namespace js
}  // namespace prometheus
