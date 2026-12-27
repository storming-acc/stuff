#pragma once

// Port of src/newvm.js: the read-only "new Prometheus VM" probe. It locates the five-parameter
// dispatcher function and the scattered data tables in the parsed chunk, extracts the encoded
// VM layout, classifies each opcode block and re-lowers the VM program back to Lua.

#include "js_ast.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace prometheus {
namespace newvm {

struct Recovered {
  js::S code;
  std::vector<std::string> notes;
  std::string kind;
};

// flow.js newvm.recover (aj): returns nullopt on any miss; `get_chunk` supplies the parsed
// (and lowered) chunk, parsing lazily exactly like the bridge's `chunk ??= parse(source)`.
std::optional<Recovered> recover(const std::u16string& source,
                                 const std::function<js::NP&()>& get_chunk);

// flow.js newvm.identify (ak): the fast lexical gate used by the bridge.
bool identify(const std::u16string& source);

}  // namespace newvm
}  // namespace prometheus
