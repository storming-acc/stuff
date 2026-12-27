#include "../core/parser.hpp"

#include <iostream>
#include <iterator>
#include <string>

namespace {
std::u16string decode_utf8(const std::string& input) {
  std::u16string out;
  for (std::size_t i = 0; i < input.size();) {
    const auto first = static_cast<unsigned char>(input[i++]);
    std::uint32_t cp = first;
    unsigned count = 0;
    if ((first & 0xe0) == 0xc0) { cp = first & 0x1f; count = 1; }
    else if ((first & 0xf0) == 0xe0) { cp = first & 0x0f; count = 2; }
    else if ((first & 0xf8) == 0xf0) { cp = first & 0x07; count = 3; }
    for (unsigned n = 0; n < count && i < input.size(); ++n) cp = (cp << 6) | (static_cast<unsigned char>(input[i++]) & 0x3f);
    if (cp <= 0xffff) out.push_back(static_cast<char16_t>(cp));
    else { cp -= 0x10000; out.push_back(static_cast<char16_t>(0xd800 + (cp >> 10))); out.push_back(static_cast<char16_t>(0xdc00 + (cp & 0x3ff))); }
  }
  return out;
}
}

int main() {
  std::string input((std::istreambuf_iterator<char>(std::cin)), {});
  const auto source = decode_utf8(input);
  try {
    const auto result = prometheus::parse(source);
    std::cout << "OK " << result.root->children.front()->children.size() << '\n';
  } catch (const prometheus::ParseError& error) {
    std::cout << "ERR " << error.line << ' ' << error.column << '\n';
  }
}
