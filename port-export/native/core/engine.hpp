#pragma once

// Port of src/flow.js module `bg` (flow.js 13189–13317): the Context (notes, stats, warnings,
// resolution) and the layer driver that runs the eleven recovery passes — up to eight layers of
// the non-final passes with the deep sub-loop (03-str, 06-proxy, 07-opt) after 07-opt, the
// wrapper/detect continue test, then the four final passes once.

#include "js_ast.hpp"
#include "scope.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace prometheus {
namespace engine {

struct Note {
  std::string step;
  std::string message;
  long count = 0;
};

struct Warning {
  std::string step;
  std::string message;
};

// flow.js run() options (the fields the reference driver reads).
struct Options {
  bool strict = false;    // rethrow step failures instead of warning
  bool verbose = false;   // print step stacks to stderr
  std::string trace;      // directory for per-step dumps ("" disables)
  std::set<std::string> only;
  std::set<std::string> skip;
  // flow.js options.pt: called with ("start"|"end", step, pass, layer).
  std::function<void(const std::string& event, const std::string& step, long pass, long layer)>
      pt;
};

class Context {
 public:
  explicit Context(js::JN block) : chunk_(std::move(block)) {}

  js::JN& chunk() { return chunk_; }
  const std::vector<Note>& notes() const { return notes_; }
  const std::vector<Warning>& warnings() const { return warnings_; }
  const std::map<std::string, long>& stats() const { return stats_; }

  // flow.js note(): records under the current step.
  void note(std::string message, long count);
  void warn(std::string message);
  void bump(const std::string& key, long amount = 1);
  long stat(const std::string& key) const;

  // flow.js ctx.resolve(): detach the previous bindings, then resolve again.
  void resolve();

  // flow.js ctx.source(): the unparser's view of the chunk.
  std::u16string source() const;

  const std::string& step() const { return step_; }
  void set_step(std::string name) { step_ = std::move(name); }

 private:
  js::JN chunk_;
  // Every resolution stays alive: passes hold binding pointers from earlier resolves (the
  // reference relies on the same object lifetimes through its closures).
  std::vector<js::Resolution> resolutions_;
  std::vector<Note> notes_;
  std::vector<Warning> warnings_;
  std::map<std::string, long> stats_;
  std::string step_;
};

// flow.js `Ht` (01-wrap): the block ends in `return (function(...) ... end)(...)`.
bool has_wrapper(const js::JN& block);

// flow.js run (u): the full layer driver. Takes the parsed block (flow.js `chunk.body`).
Context run(js::JN block, const Options& options);

}  // namespace engine
}  // namespace prometheus
