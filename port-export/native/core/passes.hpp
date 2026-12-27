#pragma once

// Recovery passes ported from src/flow.js. Each pass operates on the JavaScript-shaped
// tree (js_ast.hpp) and is gated against the JavaScript pass by scripts/diff-passes.js.

#include "js_ast.hpp"
#include "parser.hpp"

#include <cstddef>
#include <string>

namespace prometheus {
namespace js {
// Implemented in format.cpp (lowering and printing of JavaScript-shaped blocks).
NP lower_block_public(const Node& node);
std::u16string unparse_block_public(const JN& block);
// src/flow.js module g `y`: a plain identifier that is not a keyword.
bool plain_identifier_public(const std::u16string& name);
}  // namespace js

// Lowers a parsed chunk (root of parse()) to a JavaScript-shaped block.
js::NP lower_chunk(const Node& chunk);

// Prints a block exactly as src/flow.js unparse() prints a chunk body.
std::u16string unparse_block(const js::JN& block);

namespace passes {

// src/flow.js 01-wrap: removes trailing `return (function(...) body end)(...)` wrappers.
// Gives up after 65 splices, like the JavaScript loop. Returns the number of layers removed.
std::size_t unwrap_layers(js::JN& block);

// src/flow.js 02-fold: folds literal arithmetic, concatenation, unary minus and parens.
// Only the default operator set of the reference pass is folded. Returns the fold count.
std::size_t fold_constants(js::JN& block);

// src/flow.js 02-fold `ar` as 07-opt calls it: the comparison, `and`, `or` and `not` operators are
// folded too. Returns the fold count.
std::size_t fold_optimizer(js::JN& block);

}  // namespace passes
}  // namespace prometheus
