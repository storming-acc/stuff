#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace prometheus {

// Ports of the string-level front-end passes in src/base.js, src/name.js and
// src/bridge.js. Inputs and outputs are UTF-16 code units, matching the JavaScript
// strings they replace.

// src/base.js stripcomments(): removes -- comments outside quoted strings.
std::u16string strip_comments(std::u16string_view source);

// src/base.js simple(): the fallback formatter. std::nullopt is JavaScript's null.
std::optional<std::u16string> simple_format(std::u16string_view source);

// src/name.js normalize(): CRLF to LF, trims, ends with one newline.
std::u16string normalize_source(std::u16string_view source);

// src/bridge.js roles(): rewrites generated p<digits> parameter tokens outside
// comments and strings.
std::u16string roles_source(std::u16string_view source);

}  // namespace prometheus
