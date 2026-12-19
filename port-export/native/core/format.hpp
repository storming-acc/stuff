#pragma once

#include "parser.hpp"

#include <string>
#include <string_view>

namespace prometheus {

// Port of the JavaScript unparser in src/flow.js (module "i"): produces the
// same canonical text as unparse(parse(source)). Input is UTF-16 code units,
// as produced by the UTF-8 decoder. Throws ParseError for syntax and
// std::runtime_error for constructs the JavaScript parser does not accept.
std::u16string unparse_js(std::u16string_view source);

// Formats an already-parsed tree (root is the chunk node from parse()).
std::u16string unparse_js_tree(const Node& chunk, std::u16string_view source);

// Number and string formatting helpers exposed for tests.
std::u16string js_number_text(double value);
std::u16string js_string_literal(std::u16string_view value);
double js_number_value(std::u16string_view text);

}  // namespace prometheus
