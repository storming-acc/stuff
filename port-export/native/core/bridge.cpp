#include "bridge.hpp"

#include "engine.hpp"
#include "frontend.hpp"
#include "identify.hpp"
#include "newvm.hpp"
#include "parser.hpp"
#include "passes.hpp"
#include "renamer.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <cstdint>
#include <optional>
#include <vector>

namespace prometheus {
namespace bridge {
namespace {

// ------------------------------------------------------------------ sha256 (base.js key)
struct Sha256 {
  std::uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  std::uint64_t total = 0;
  std::array<unsigned char, 64> block{};
  std::size_t used = 0;

  static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

  void compress(const unsigned char* data) {
    static const std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
        0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
        0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
        0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
        0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
        0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<std::uint32_t>(data[i * 4]) << 24) |
             (static_cast<std::uint32_t>(data[i * 4 + 1]) << 16) |
             (static_cast<std::uint32_t>(data[i * 4 + 2]) << 8) |
             static_cast<std::uint32_t>(data[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; ++i) {
      const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const std::uint32_t ch = (e & f) ^ (~e & g);
      const std::uint32_t temp1 = h + s1 + ch + k[i] + w[i];
      const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;
      h = g; g = f; f = e; e = d + temp1;
      d = c; c = b; b = a; a = temp1 + temp2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
  }

  void update(const unsigned char* data, std::size_t size) {
    total += size;
    while (size) {
      const std::size_t take = std::min(size, block.size() - used);
      for (std::size_t i = 0; i < take; ++i) block[used + i] = data[i];
      used += take;
      data += take;
      size -= take;
      if (used == block.size()) {
        compress(block.data());
        used = 0;
      }
    }
  }

  std::string hex() {
    const std::uint64_t bits = total * 8;
    const unsigned char pad = 0x80;
    update(&pad, 1);
    const unsigned char zero = 0;
    while (used != 56) update(&zero, 1);
    unsigned char length[8];
    for (int i = 0; i < 8; ++i) length[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
    update(length, 8);
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (std::uint32_t word : state) {
      for (int shift = 28; shift >= 0; shift -= 4) out.push_back(digits[(word >> shift) & 0xF]);
    }
    return out;
  }
};

std::string utf8_bytes(const std::u16string& source) {
  std::string out;
  for (std::size_t i = 0; i < source.size(); ++i) {
    std::uint32_t code = source[i];
    if (code >= 0xd800 && code <= 0xdbff && i + 1 < source.size() && source[i + 1] >= 0xdc00 &&
        source[i + 1] <= 0xdfff) {
      code = 0x10000 + ((code - 0xd800) << 10) + (source[++i] - 0xdc00);
    } else if (code >= 0xd800 && code <= 0xdfff) {
      code = 0xfffd;
    }
    if (code <= 0x7f) {
      out.push_back(static_cast<char>(code));
    } else if (code <= 0x7ff) {
      out.push_back(static_cast<char>(0xc0 | (code >> 6)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else if (code <= 0xffff) {
      out.push_back(static_cast<char>(0xe0 | (code >> 12)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    } else {
      out.push_back(static_cast<char>(0xf0 | (code >> 18)));
      out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
    }
  }
  return out;
}

// ------------------------------------------------------------------ cache (Bridge)
// flow.js Bridge: an insertion-ordered Map with move-to-end on hit (the delete/set pair).
struct CacheEntry {
  std::string id;
  std::u16string plain;
  std::optional<std::u16string> renamed;
  std::size_t size = 0;
};

constexpr std::size_t kMaxEntries = 32;
constexpr std::size_t kMaxChars = 8'000'000;

std::vector<CacheEntry>& cache() {
  static std::vector<CacheEntry> entries;
  return entries;
}

std::size_t& cache_chars() {
  static std::size_t chars = 0;
  return chars;
}

// renamer.js renameCode: the AST-based native equivalent parses the recovered code first.
std::u16string rename_code(const std::u16string& code) {
  try {
    auto parsed = parse(code);
    return rename_generated(code, *parsed.root).source;
  } catch (...) {
    return code;
  }
}

}  // namespace

std::string key(const std::u16string& source) {
  Sha256 sha;
  const std::string bytes = utf8_bytes(source);
  sha.update(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
  return sha.hex();
}

std::u16string recover(const std::u16string& source) {
  const std::optional<std::u16string> fallback = simple_format(source);
  // Detection is only a gate: `force` decides what a failed probe may fall back to.
  const bool force = !fallback.has_value() || newvm::identify(source);
  js::NP chunk;
  const auto get_chunk = [&]() -> js::NP& {
    if (!chunk) {
      auto parsed = parse(source);
      chunk = lower_chunk(*parsed.root);
    }
    return chunk;
  };
  try {
    const std::optional<newvm::Recovered> vm = newvm::recover(source, get_chunk);
    if (vm && !vm->code.empty()) return roles_source(vm->code);
    if (!force) {
      const bool matched = identify::matches(source, [&]() -> js::JN& { return *get_chunk(); });
      if (!matched) return *fallback;
    }
  } catch (...) {
    // A failed VM probe can still fall back to the regular pipeline. A syntax error cannot.
    if (!chunk || !force) return force ? source : fallback.value_or(source);
  }
  try {
    engine::Options options;
    engine::Context ctx = engine::run(std::move(*get_chunk()), options);
    if (std::getenv("PROM_DEBUG")) {
      for (const auto& note : ctx.notes()) {
        std::cerr << "[note] " << note.step << " (" << note.count << ") " << note.message << "\n";
      }
      for (const auto& warning : ctx.warnings()) {
        std::cerr << "[warn] " << warning.step << ": " << warning.message << "\n";
      }
      for (const auto& entry : ctx.stats()) {
        if (entry.first.rfind("time.", 0) != 0) {
          std::cerr << "[stat] " << entry.first << " = " << entry.second << "\n";
        }
      }
    }
    return roles_source(ctx.source());
  } catch (...) {
    return force ? source : fallback.value_or(source);
  }
}

std::u16string ask(const std::u16string& source, bool rename) {
  std::vector<CacheEntry>& entries = cache();
  std::size_t& chars = cache_chars();
  const std::string id = key(source);
  std::size_t previous_size = 0;
  CacheEntry* found = nullptr;
  for (auto& entry : entries) {
    if (entry.id == id) {
      found = &entry;
      previous_size = entry.size;
      break;
    }
  }
  CacheEntry entry;
  if (found) {
    entry = *found;
  } else {
    entry.plain = normalize_source(recover(source));
    entry.size = entry.plain.size();
  }
  std::u16string output = entry.plain;
  if (rename) {
    if (entry.renamed) {
      output = *entry.renamed;
    } else {
      output = rename_code(entry.plain);
      const std::size_t extra = output == entry.plain ? 0 : output.size();
      if (entry.size + extra <= kMaxChars) {
        entry.renamed = extra ? std::optional<std::u16string>(output)
                              : std::optional<std::u16string>(entry.plain);
        entry.size += extra;
      }
    }
  }
  if (entry.size > kMaxChars) return output;
  for (auto it = entries.begin(); it != entries.end(); ++it) {
    if (it->id == id) {
      chars -= it->size;
      entries.erase(it);
      break;
    }
  }
  (void)previous_size;
  while (entries.size() >= kMaxEntries || chars + entry.size > kMaxChars) {
    chars -= entries.front().size;
    entries.erase(entries.begin());
  }
  entry.id = id;
  entries.push_back(entry);
  chars += entry.size;
  return output;
}

void close() {
  cache().clear();
  cache_chars() = 0;
}

}  // namespace bridge
}  // namespace prometheus
