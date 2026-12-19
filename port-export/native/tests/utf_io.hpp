#pragma once

// UTF-8 conversion shared by the native test drivers.
#include <cstdint>
#include <string>

namespace utf_io {
inline std::u16string decode(const std::string& in) {
  std::u16string out;
  for (std::size_t i = 0; i < in.size();) {
    const auto b = static_cast<unsigned char>(in[i++]);
    std::uint32_t cp = b;
    unsigned extra = 0;
    std::uint32_t minimum = 0;
    if ((b & 0xe0) == 0xc0) { cp = b & 0x1f; extra = 1; minimum = 0x80; }
    else if ((b & 0xf0) == 0xe0) { cp = b & 0x0f; extra = 2; minimum = 0x800; }
    else if ((b & 0xf8) == 0xf0) { cp = b & 0x07; extra = 3; minimum = 0x10000; }
    else if (b >= 0x80) { out.push_back(0xfffd); continue; }
    for (unsigned k = 0; k < extra && i < in.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(in[i++]) & 0x3f);
    if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
    if (cp <= 0xffff) out.push_back(static_cast<char16_t>(cp));
    else { cp -= 0x10000; out.push_back(static_cast<char16_t>(0xd800 + (cp >> 10))); out.push_back(static_cast<char16_t>(0xdc00 + (cp & 0x3ff))); }
  }
  return out;
}

inline std::string encode(const std::u16string& in) {
  std::string out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    std::uint32_t cp = in[i];
    if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < in.size() && in[i + 1] >= 0xdc00 && in[i + 1] <= 0xdfff) {
      cp = 0x10000 + ((cp - 0xd800) << 10) + (in[++i] - 0xdc00);
    } else if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;
    if (cp < 0x80) out.push_back(static_cast<char>(cp));
    else if (cp < 0x800) { out.push_back(static_cast<char>(0xc0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3f))); }
    else if (cp < 0x10000) { out.push_back(static_cast<char>(0xe0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f))); out.push_back(static_cast<char>(0x80 | (cp & 0x3f))); }
    else { out.push_back(static_cast<char>(0xf0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f))); out.push_back(static_cast<char>(0x80 | (cp & 0x3f))); }
  }
  return out;
}
}  // namespace utf_io
