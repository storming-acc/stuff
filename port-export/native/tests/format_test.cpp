// Unit checks for the JavaScript-compatible number and string formatting used by
// `prometheus-native --format`. Expected values were taken from the JavaScript
// unparser (src/flow.js) for the same inputs.
#include "../core/format.hpp"

#include <cassert>
#include <string>

namespace {
std::string narrow(const std::u16string& text) {
  std::string out;
  for (char16_t c : text) out.push_back(static_cast<char>(c));
  return out;
}
void expect_number(double value, const char* expected) {
  assert(narrow(prometheus::js_number_text(value)) == expected);
}
}  // namespace

int main() {
  expect_number(1e21, "1e+21");
  expect_number(1e-7, "1e-7");
  expect_number(123456.789, "123456.789");
  expect_number(9007199254740992.0, "9007199254740992");
  expect_number(1.5e300, "1.5e+300");
  expect_number(0.000001, "0.000001");
  expect_number(5e-324, "5e-324");
  expect_number(3.5, "3.5");
  expect_number(1.0 / 0.0, "math.huge");
  expect_number(0.0, "0");

  assert(prometheus::js_number_value(u"0x1F") == 31);
  assert(prometheus::js_number_value(u"1.25E+2") == 125);
  assert(prometheus::js_number_value(u".5") == 0.5);
  assert(prometheus::js_number_value(u"0XfF") == 255);

  assert(narrow(prometheus::js_string_literal(u"a\tb")) == "\"a\\tb\"");
  assert(narrow(prometheus::js_string_literal(u"x\ny")) == "[[\nx\ny]]");
  assert(narrow(prometheus::js_string_literal(u"AB")) == "\"AB\"");
  assert(narrow(prometheus::js_string_literal(u"]]")) == "\"]]\"");

  // Whole-program checks: the printed source must match the JavaScript unparser.
  assert(narrow(prometheus::unparse_js(u"return 1e21\n")) == "return 1e+21\n");
  assert(narrow(prometheus::unparse_js(u"return -2^2, not 1==2\n")) == "return -2 ^ 2, not 1 == 2\n");
  assert(narrow(prometheus::unparse_js(u"x += 2\n")) == "x = x + 2\n");
  return 0;
}
