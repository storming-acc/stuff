// Test driver for the front-end ports: `frontend_cli <op>` reads UTF-8 from stdin
// and writes the result as UTF-8. Operations: strip, simple, normalize, roles.
// `simple` exits with status 3 when the JavaScript version would return null.
#include "../core/frontend.hpp"
#include "utf_io.hpp"

#include <cstdio>
#include <iostream>
#include <iterator>
#include <string>

namespace {
using utf_io::decode;
using utf_io::encode;
}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) { std::cerr << "usage: frontend_cli strip|simple|normalize|roles\n"; return 2; }
  const std::string op = argv[1];
  const std::string bytes((std::istreambuf_iterator<char>(std::cin)), {});
  const auto source = decode(bytes);
  std::u16string result;
  if (op == "strip") result = prometheus::strip_comments(source);
  else if (op == "normalize") result = prometheus::normalize_source(source);
  else if (op == "roles") result = prometheus::roles_source(source);
  else if (op == "simple") {
    const auto value = prometheus::simple_format(source);
    if (!value) return 3;
    result = *value;
  } else { std::cerr << "unknown operation\n"; return 2; }
  const auto encoded = encode(result);
  std::fwrite(encoded.data(), 1, encoded.size(), stdout);
  return 0;
}
