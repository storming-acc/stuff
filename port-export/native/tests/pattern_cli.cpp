// Driver for the Lua pattern matcher (native/core/lua_pattern.cpp, flow.js module s). Each input
// line is "find <hex source> <hex pattern> <init>" (init 0-based). Output per line:
//   nil                                  (no match)
//   match <start> <end> <captures>       followed by one line per capture: "s<hex>" or "p<position>"
//   error <message>                      (a pattern error)
// scripts/diff-pattern.js prints the same lines from the JavaScript reference.
#include <iostream>
#include <sstream>
#include <string>

#include "../core/evaluator.hpp"
#include "../core/lua_pattern.hpp"

namespace {

// "-" stands for the empty string.
std::string unhex(const std::string& text) {
  if (text == "-") return "";
  std::string out;
  for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
    out += static_cast<char>(std::stoi(text.substr(i, 2), nullptr, 16));
  }
  return out;
}

std::string hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const unsigned char c : bytes) {
    out += digits[c >> 4];
    out += digits[c & 15];
  }
  return out;
}

}  // namespace

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    std::string command, source, pattern;
    long init = 0;
    in >> command >> source >> pattern >> init;
    if (command != "find") continue;
    const std::string src = unhex(source);
    const std::string pat = unhex(pattern);
    try {
      const auto found = prometheus::lua_pattern::find(src, pat, init);
      if (!found) {
        std::cout << "nil\n";
        continue;
      }
      std::cout << "match " << found->start << " " << found->end << " " << found->captures.size() << "\n";
      for (const auto& capture : found->captures) {
        if (capture.is_position) {
          std::cout << "p" << capture.position << "\n";
        } else {
          std::cout << "s" << hex(capture.text) << "\n";
        }
      }
    } catch (const prometheus::evaluator::LuaError& error) {
      std::cout << "error " << error.what() << "\n";
    }
  }
  return 0;
}
