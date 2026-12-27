// Driver for the 03-str fold pass (native/core/str_pass.cpp, run_pass). Reads Lua chunks separated
// by a line "#####". For each chunk, prints the folded chunk (JavaScript-compatible unparse), then:
//   @@
//   note <count> <message>        (one per note, in order)
//   bump <name> <count>           (one per bump, in order)
//   #####
// A chunk that does not parse prints "invalid" in place of its report.
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../core/parser.hpp"
#include "../core/passes.hpp"
#include "../core/scope.hpp"
#include "../core/str_pass.hpp"

namespace {

std::string ascii(const std::u16string& text) {
  std::string out;
  for (const char16_t unit : text) out += static_cast<char>(unit < 0x80 ? unit : '?');
  return out;
}

void report(const std::string& source, std::ostream& out) {
  prometheus::ParseResult parsed;
  prometheus::js::NP chunk;
  try {
    parsed = prometheus::parse(std::u16string(source.begin(), source.end()));
    chunk = prometheus::lower_chunk(*parsed.root);
  } catch (...) {
    out << "invalid\n";
    return;
  }
  // Every resolution is kept alive: the pass holds binding pointers from earlier ones.
  std::vector<prometheus::js::Resolution> resolutions;
  const auto resolve = [&] { resolutions.push_back(prometheus::js::resolve(*chunk)); };
  const prometheus::strpass::PassReport result = prometheus::strpass::run_pass(*chunk, resolve);
  std::string text = ascii(prometheus::unparse_block(*chunk));
  if (text.empty() || text.back() != '\n') text += '\n';
  out << text << "@@\n";
  for (const auto& [message, count] : result.notes) out << "note " << count << " " << message << "\n";
  for (const auto& [name, count] : result.bumps) out << "bump " << name << " " << count << "\n";
}

}  // namespace

int main() {
  std::stringstream all;
  all << std::cin.rdbuf();
  std::string block;
  std::string line;
  std::istringstream lines(all.str());
  while (std::getline(lines, line)) {
    if (line == "#####") {
      report(block, std::cout);
      std::cout << "#####\n";
      block.clear();
    } else {
      block += line + "\n";
    }
  }
  return 0;
}
