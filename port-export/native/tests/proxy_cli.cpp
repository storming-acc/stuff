// Driver for the 06-proxy probes (native/core/proxy.cpp). Reads one case per line:
//   accessor <key> <source>   or   pure - <source>
// where <source> is a Lua function expression on one line. Prints one result per line:
//   set | get | null   (accessor)      pure | impure   (pure)
// A source that does not parse, or is not a function, prints "invalid".
#include <iostream>
#include <string>

#include "../core/evaluator.hpp"
#include "../core/parser.hpp"
#include "../core/passes.hpp"
#include "../core/proxy.hpp"

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    const std::size_t first = line.find(' ');
    const std::size_t second = first == std::string::npos ? first : line.find(' ', first + 1);
    if (second == std::string::npos) {
      std::cout << "invalid\n";
      continue;
    }
    const std::string mode = line.substr(0, first);
    const std::string key = line.substr(first + 1, second - first - 1);
    const std::string body = "return " + line.substr(second + 1);
    prometheus::ParseResult parsed;
    prometheus::js::NP chunk;
    try {
      parsed = prometheus::parse(std::u16string(body.begin(), body.end()));
      chunk = prometheus::lower_chunk(*parsed.root);
    } catch (...) {
      std::cout << "invalid\n";
      continue;
    }
    const prometheus::js::JN* fn = nullptr;
    if (chunk && chunk->list.size() == 1 && chunk->list[0]->list.size() == 1) fn = chunk->list[0]->list[0].get();
    if (!fn || fn->kind != prometheus::js::JK::Function) {
      std::cout << "invalid\n";
      continue;
    }
    if (mode == "accessor") {
      const auto result = prometheus::proxy::classify_accessor(*fn, key);
      std::cout << (result ? *result : std::string("null")) << "\n";
    } else if (mode == "pure") {
      std::cout << (prometheus::proxy::pure_thunk(*fn) ? "pure" : "impure") << "\n";
    } else {
      std::cout << "invalid\n";
    }
  }
  return 0;
}
