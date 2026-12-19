#pragma once

#include "parser.hpp"

#include <string>
#include <string_view>

namespace prometheus {

// Canonical Lua source emitter for AST constructs represented by native/parser.
// A source view is required to preserve type declarations whose type syntax is
// intentionally opaque to the current parser.
std::u16string print(const Node& root, std::u16string_view source);

}  // namespace prometheus
