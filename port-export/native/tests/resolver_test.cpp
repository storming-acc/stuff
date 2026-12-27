#include "../core/parser.hpp"
#include "../core/resolver.hpp"

#include <cassert>
#include <string>

int main() {
  auto parsed = prometheus::parse(u"local outer=1\nlocal f=function(x)\n local y=x+outer\n do local outer=2; y=outer end\n return y\nend\nfor outer in iter(outer) do print(outer) end\nreturn f(outer)");
  auto result = prometheus::resolve(*parsed.root);
  assert(result.bindings.size() == 6);
  assert(result.bindings[0].name == u"outer");
  assert(result.bindings[0].reads.size() == 3); // closure, iterator expression, final call.
  assert(result.bindings[1].name == u"f");
  assert(result.bindings[2].name == u"x" && result.bindings[2].reads.size() == 1);
  assert(result.bindings[3].name == u"y");
  assert(result.bindings[3].reads.size() == 1 && result.bindings[3].writes.size() == 1);
  assert(result.bindings[4].name == u"outer" && result.bindings[4].reads.size() == 1);
  assert(result.bindings[5].name == u"outer" && result.bindings[5].reads.size() == 1);
  assert(result.global_reads == 2); // iter and print.

  auto shadow = prometheus::parse(u"local v=1\ndo local v=v\n print(v) end\nrepeat local r=1 until r>0");
  auto shadow_result = prometheus::resolve(*shadow.root);
  assert(shadow_result.bindings.size() == 3);
  assert(shadow_result.bindings[0].reads.size() == 1); // initializer sees outer v.
  assert(shadow_result.bindings[1].reads.size() == 1);
  assert(shadow_result.bindings[2].reads.size() == 1); // repeat condition sees block local.

  auto branches = prometheus::parse(u"local v=1\nif cond then local x=v elseif other then local z=v else local y=v end\nlocal t={key=v, [key]=v}");
  auto branch_result = prometheus::resolve(*branches.root);
  assert(branch_result.bindings[0].reads.size() == 4); // Both branch initializers plus table value/key uses.
  assert(branch_result.global_reads == 3); // cond, other, dynamic table key.
}
