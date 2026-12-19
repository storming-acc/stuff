#pragma once

// Port of src/bridge.js (recover + the cached Bridge.ask entry) with src/base.js `key`.

#include <string>

namespace prometheus {
namespace bridge {

// flow.js bridge recover(source): the VM probe first, then the full engine on the same parse,
// with `simple` as the fallback for ordinary files.
std::u16string recover(const std::u16string& source);

// flow.js Bridge.ask: LRU-cached recover + normalize, with the optional rename pass.
std::u16string ask(const std::u16string& source, bool rename = false);

// flow.js Bridge.close.
void close();

// base.js key(source): the sha256 hex digest of the UTF-8 source.
std::string key(const std::u16string& source);

}  // namespace bridge
}  // namespace prometheus
