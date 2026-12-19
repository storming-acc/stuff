#pragma once

// Port of src/flow.js module `z`, class `Evaluator` (flow.js 4568-5174): the 03-str decoder
// evaluator. It runs the chunk's top-level statements one at a time in the interpreter's root scope,
// keeps the bindings whose values it can determine (`values`), marks what must not be folded
// (`unfoldable`, `tainted`), and folds expressions to literals (`fold`, the JS `Kr`).
// The pass that uses it (flow.js `aa`, driver `bb`) is in str_pass.cpp: foldStatement, `ba` and `ai`.
//
// Divergences from the JavaScript, all from the native interpreter subset (evaluator.hpp):
// - the stdlib names of the sandbox and of `impure` are only those the native interpreter installs
//   (setmetatable, error, pcall, xpcall); string, table, math and the others are absent;
// - a table key of NaN is not supported by the runtime table.

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "evaluator.hpp"
#include "js_ast.hpp"
#include "runtime.hpp"
#include "scope.hpp"

namespace prometheus {
namespace decoder {

class Evaluator {
 public:
  // flow.js new Evaluator(chunk, options): `chunk` is the resolved chunk Block (resolve() already run).
  // `step_limit` is flow.js options.x (default 4e7).
  explicit Evaluator(js::JN& chunk, long step_limit = 40000000);
  ~Evaluator();
  Evaluator(const Evaluator&) = delete;
  Evaluator& operator=(const Evaluator&) = delete;

  // flow.js prepare(callback). `callback(statement, index)` runs before each statement; it may be null.
  Evaluator& prepare(const std::function<void(js::JN&, std::size_t)>& callback = nullptr);

  // flow.js Kr(node, single): a literal node for the value of `node`, or null when the value cannot
  // be determined or is not a literal (nil, boolean, number or string).
  js::NP fold(const js::JN& node, bool single = false);

  // flow.js foldStatement (one statement) and ba (the whole chunk): the counts of the folds.
  struct FoldCounts {
    std::size_t folded = 0;
    std::size_t strings = 0;
  };
  FoldCounts fold_statement(js::JN& statement);
  FoldCounts fold_indexes(js::JN& chunk);
  // flow.js ai: removes the decoder statements nobody needs; returns how many were removed.
  std::size_t remove_prelude(js::JN& chunk);

  // The state prepare leaves behind (the JavaScript fields of the same names).
  struct Declaration {
    const js::Binding* binding;
    js::S name;
  };
  const std::vector<const js::JN*>& skipped() const;
  std::size_t failure_count() const;
  const std::vector<Declaration>& declarations() const;
  const std::map<const js::Binding*, runtime::Value>& values() const;
  const std::set<const js::Binding*>& unfoldable() const;
  const std::set<const js::Binding*>& tainted() const;
  std::size_t cache_count() const;
  evaluator::Machine& machine();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace decoder
}  // namespace prometheus
