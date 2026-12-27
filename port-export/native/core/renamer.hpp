#pragma once

#include "parser.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace prometheus {

struct RenameResult {
  std::u16string source;
  std::size_t renamed_bindings = 0;
};

// Renames generated local identifiers using syntax-directed Roblox/Luau hints.
// It edits only resolved local bindings and preserves all other source bytes.
RenameResult rename_generated(std::u16string_view source, Node& ast);

}  // namespace prometheus
