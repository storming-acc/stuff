#include "../core/optimizer.hpp"
#include "../core/parser.hpp"
#include "../core/printer.hpp"

#include <cassert>
#include <string>

int main() {
  const std::u16string source = u"local x=(2+3)*4\nif false then x=99 else x=x+1 end\nwhile false do x=0 end\nreturn x, if true then 6 else 7";
  auto parsed = prometheus::parse(source);
  const auto stats = prometheus::optimize(*parsed.root);
  assert(stats.folded_expressions >= 3);
  assert(stats.removed_branches == 1);
  assert(stats.removed_loops == 1);
  const auto output = prometheus::print(*parsed.root, source);
  assert(output.find(u"local x = 20") != std::u16string::npos);
  assert(output.find(u"while") == std::u16string::npos);
  assert(output.find(u"if false") == std::u16string::npos);
  assert(output.find(u"return x, 6") != std::u16string::npos);
  assert(prometheus::parse(output).root != nullptr);

  // Lua's truthiness treats numeric zero as true, unlike JavaScript.
  const std::u16string zero_source = u"if 0 then return 1 else return 2 end";
  auto zero = prometheus::parse(zero_source);
  prometheus::optimize(*zero.root);
  const auto zero_output = prometheus::print(*zero.root, zero_source);
  assert(zero_output.find(u"return 1") != std::u16string::npos);
  assert(zero_output.find(u"return 2") == std::u16string::npos);

  const std::u16string propagated_source = u"local v=2\nlocal a=v+3\nv=4\nif v==4 then return a+v else return 0 end";
  auto propagated = prometheus::parse(propagated_source);
  prometheus::optimize(*propagated.root);
  const auto propagated_output = prometheus::print(*propagated.root, propagated_source);
  assert(propagated_output.find(u"return 9") != std::u16string::npos);
  assert(propagated_output.find(u"return 0") == std::u16string::npos);

  const std::u16string postfix_source = u"local value=1\nreturn value.member";
  auto postfix = prometheus::parse(postfix_source);
  prometheus::optimize(*postfix.root);
  const auto postfix_output = prometheus::print(*postfix.root, postfix_source);
  assert(postfix_output.find(u"(1).member") != std::u16string::npos);
  assert(prometheus::parse(postfix_output).root != nullptr);
}
