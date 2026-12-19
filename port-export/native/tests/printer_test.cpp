#include "../core/parser.hpp"
#include "../core/printer.hpp"
#include "../core/resolver.hpp"

#include <cassert>
#include <string>

int main() {
  const std::u16string source = u"local total=0\nlocal function add(x)\n total=total+x\nend\nfunction t:run(x) return x end\nfor i=1,3 do\n if i>1 then add(i) else total+=1 end\nend\nlocal t={value=total,[\"key\"]=2}\nreturn t.value, (function(x) return x^2 end)(total)";
  auto first = prometheus::parse(source);
  auto output = prometheus::print(*first.root, source);
  auto second = prometheus::parse(output);
  auto first_bindings = prometheus::resolve(*first.root);
  auto second_bindings = prometheus::resolve(*second.root);
  assert(!output.empty());
  assert(output.find(u"function t:run(x)") != std::u16string::npos);
  assert(first_bindings.bindings.size() == second_bindings.bindings.size());
  assert(first_bindings.global_reads == second_bindings.global_reads);
  assert(first_bindings.global_writes == second_bindings.global_writes);

  const std::u16string luau = u"type Id = string | number\nexport type Box<T> = { value: T }\nreturn value :: Box<string>";
  auto luau_ast = prometheus::parse(luau);
  const auto luau_output = prometheus::print(*luau_ast.root, luau);
  assert(luau_output.find(u"export type Box<T>") != std::u16string::npos);
  assert(prometheus::parse(luau_output).root != nullptr);
}
