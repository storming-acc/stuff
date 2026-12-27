#pragma once

// Port of src/flow.js module `bh` (flow.js 13318–13700) and of the trailing `bl` fast-path
// regexes (flow.js 13818+): the lexical Prometheus scan (`ad`), the name and shape surveys
// (`ae`, `aq`), the weighted evidence report and the boolean `identify`/`matches` gates that
// decide whether a payload goes through the recovery pipeline.

#include "js_ast.hpp"

#include <functional>
#include <string>
#include <vector>

namespace prometheus {
namespace identify {

struct Counts {
  long tokens = 0;
  long strings = 0;
  long numbers = 0;
  long ln = 0;      // table entries separated by ';'
  long qe = 0;      // tables mixing ',' and ';'
  long un = 0;      // strings with numeric escapes for printable text
  long Fe = 0;      // mixed-case hexadecimal numbers
  long Ce = 0;      // named string escapes
  long le = 0;      // numeric string escapes
  long Ne = 0;      // unescaped printable characters
  long banner = 0;  // text outside the token stream
};

struct Scan {
  std::vector<std::string> violations;
  Counts counts;
  bool truncated = false;
};

struct Evidence {
  long weight = 0;
  std::string label;
};

struct Report {
  bool prometheus = false;
  std::vector<std::string> reasons;
  std::vector<Evidence> evidence;
  long weight = 0;
  long required = 1;
};

// flow.js `bl`: the three regex families that accept a payload outright.
bool fast_path(std::u16string_view source);

// flow.js bh identify(source, chunk): the full diagnostic report. `chunk` may be null when the
// parse failed (the reference then surveys nothing).
Report identify(std::u16string_view source, js::JN* chunk);

// flow.js bh matches(source, getChunk): the bridge's boolean gate. `get_chunk` is called only
// when the fast path misses; parse errors propagate to the caller (as the reference does).
bool matches(std::u16string_view source, const std::function<js::JN&()>& get_chunk);

}  // namespace identify
}  // namespace prometheus
