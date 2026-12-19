#include "../core/interpreter.hpp"
#include "../core/parser.hpp"

#include <cassert>
#include <cmath>
#include <stdexcept>
#include <string>

int main() {
  auto parsed = prometheus::parse(u"local sum=0\nfor i=1,4 do sum=sum+i end\nlocal function square(x) return x*x end\nlocal data={sum=sum}\nif data.sum==10 then return square(data.sum), #data end\nreturn -1");
  const auto result = prometheus::execute(*parsed.root);
  assert(result.returns.size() == 2);
  assert(result.returns[0].kind == prometheus::RuntimeValue::Kind::number && result.returns[0].number == 100);
  assert(result.returns[1].kind == prometheus::RuntimeValue::Kind::number && result.returns[1].number == 0);
  assert(result.steps < 200);

  auto recursion = prometheus::parse(u"local function fact(n) if n<=1 then return 1 else return n*fact(n-1) end end\nreturn fact(6)");
  const auto factorial = prometheus::execute(*recursion.root);
  assert(factorial.returns.size() == 1 && factorial.returns[0].number == 720);

  auto generic = prometheus::parse(u"local sum=0\nfor i,v in ipairs({2,3,5}) do sum=sum+i*v end\nreturn sum");
  const auto iterated = prometheus::execute(*generic.root);
  assert(iterated.returns.size() == 1 && iterated.returns[0].number == 23);

  auto multiple = prometheus::parse(u"local function pair() return 2,3 end\nlocal a,b=pair()\na+=b\nreturn a,b");
  const auto multiple_result = prometheus::execute(*multiple.root);
  assert(multiple_result.returns.size() == 2);
  assert(multiple_result.returns[0].number == 5 && multiple_result.returns[1].number == 3);

  auto varargs = prometheus::parse(u"local function collect(...) return ... end\nlocal a,b=collect(4,5)\nreturn a+b,b");
  const auto vararg_result = prometheus::execute(*varargs.root);
  assert(vararg_result.returns.size() == 2);
  assert(vararg_result.returns[0].number == 9 && vararg_result.returns[1].number == 5);

  auto standard = prometheus::parse(u"local function collect(...) return select(\"#\",...), unpack({...}) end\nreturn collect(3,4,5)");
  const auto standard_result = prometheus::execute(*standard.root);
  assert(standard_result.returns.size() == 4);
  assert(standard_result.returns[0].number == 3 && standard_result.returns[1].number == 3);
  assert(standard_result.returns[2].number == 4 && standard_result.returns[3].number == 5);

  auto libraries = prometheus::parse(u"return table.concat({string.upper(string.sub(\"hello\",2,4)), tostring(math.floor(2.8))}, \"-\")");
  const auto library_result = prometheus::execute(*libraries.root);
  assert(library_result.returns.size() == 1);
  assert(library_result.returns[0].kind == prometheus::RuntimeValue::Kind::string);
  assert(library_result.returns[0].string == u"ELL-2");

  auto protected_call = prometheus::parse(u"local function good() return 12,13 end\nlocal ok,a,b=pcall(good)\nlocal function bad() error(\"stop\") end\nlocal failed,message=pcall(bad)\nreturn ok,a,b,failed,type(message)");
  const auto protected_result = prometheus::execute(*protected_call.root);
  assert(protected_result.returns.size() == 5);
  assert(protected_result.returns[0].kind == prometheus::RuntimeValue::Kind::boolean && protected_result.returns[0].boolean);
  assert(protected_result.returns[1].number == 12 && protected_result.returns[2].number == 13);
  assert(protected_result.returns[3].kind == prometheus::RuntimeValue::Kind::boolean && !protected_result.returns[3].boolean);
  assert(protected_result.returns[4].kind == prometheus::RuntimeValue::Kind::string && protected_result.returns[4].string == u"string");

  auto metamethod = prometheus::parse(u"local store={}\nlocal proxy=setmetatable({}, {__index=store,__newindex=function(_,k,v) store[k]=v end})\nproxy.answer=42\nreturn proxy.answer,rawget(proxy,\"answer\"),store.answer,getmetatable(proxy).__index==store");
  const auto meta_result = prometheus::execute(*metamethod.root);
  assert(meta_result.returns.size() == 4);
  assert(meta_result.returns[0].number == 42 && meta_result.returns[1].kind == prometheus::RuntimeValue::Kind::nil);
  assert(meta_result.returns[2].number == 42);
  assert(meta_result.returns[3].kind == prometheus::RuntimeValue::Kind::boolean && meta_result.returns[3].boolean);

  auto bits = prometheus::parse(u"return bit32.band(0xffffffff,0x0f0f),bit32.bnot(0),bit32.lshift(1,31),bit32.arshift(0x80000000,31),bit32.extract(0xabcd,4,8),bit32.replace(0,10,4,4),bit32.bxor(7,3)");
  const auto bit_result = prometheus::execute(*bits.root);
  assert(bit_result.returns.size() == 7);
  assert(bit_result.returns[0].number == 3855);
  assert(bit_result.returns[1].number == 4294967295.0);
  assert(bit_result.returns[2].number == 2147483648.0);
  assert(bit_result.returns[3].number == 4294967295.0);
  assert(bit_result.returns[4].number == 188);
  assert(bit_result.returns[5].number == 160);
  assert(bit_result.returns[6].number == 4);

  auto table_builtins = prometheus::parse(u"local t={3,1,2}; table.sort(t); local f=table.find(t,2); local c=table.create(2,7); table.clear(c); return table.concat(t,','),f,#c");
  const auto table_result = prometheus::execute(*table_builtins.root);
  assert(table_result.returns.size() == 3);
  assert(table_result.returns[0].string == u"1,2,3");
  assert(table_result.returns[1].number == 2);
  assert(table_result.returns[2].number == 0);

  auto string_search = prometheus::parse(u"local a,b=string.find('abcabc','bc',3,true); return a,b,string.match('hello world','world')");
  const auto search_result = prometheus::execute(*string_search.root);
  assert(search_result.returns.size() == 3);
  assert(search_result.returns[0].number == 5);
  assert(search_result.returns[1].number == 6);
  assert(search_result.returns[2].string == u"world");

  auto limited = prometheus::parse(u"while true do end");
  prometheus::RuntimeOptions options; options.step_limit = 20;
  bool stopped = false;
  try { (void)prometheus::execute(*limited.root, options); }
  catch (const std::runtime_error& error) { stopped = std::string(error.what()).find("step limit") != std::string::npos; }
  assert(stopped);
}
