// SPDX-License-Identifier: GPL-2.0-or-later
// The entry points of the guest blocks a session translated, so that the next one can translate them before they are
// needed. Only addresses are kept: a stale entry costs a translation nothing jumps to, never wrong code.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace guest_blocks {

inline constexpr size_t kMaxBlocks = 24576;
inline constexpr char kMagic[8] = {'S', 'O', 'S', 'B', 'L', 'K', '0', '1'};

struct Header {
  char magic[8];
  uint64_t identity;
  uint32_t count;
  uint32_t checksum;
};
static_assert(sizeof(Header) == 24);

constexpr uint64_t Fnv(uint64_t hash, uint64_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) hash = (hash ^ ((value >> (8 * i)) & 0xff)) * 0x100000001b3ull;
  return hash;
}

constexpr uint64_t Identity(std::string_view build, uint64_t code_size) {
  uint64_t hash = 0xcbf29ce484222325ull;
  for (const char c : build) hash = Fnv(hash, static_cast<unsigned char>(c), 1);
  return Fnv(hash, code_size, 8);
}

inline uint32_t Checksum(std::span<const uint32_t> blocks) {
  uint64_t hash = 0xcbf29ce484222325ull;
  for (const uint32_t block : blocks) hash = Fnv(hash, block, 4);
  return static_cast<uint32_t>(hash ^ (hash >> 32));
}

inline std::vector<uint8_t> Encode(uint64_t identity, std::span<const uint32_t> blocks) {
  Header header {};
  std::memcpy(header.magic, kMagic, sizeof(kMagic));
  header.identity = identity;
  header.count = static_cast<uint32_t>(blocks.size());
  header.checksum = Checksum(blocks);
  std::vector<uint8_t> out(sizeof(header) + blocks.size_bytes());
  std::memcpy(out.data(), &header, sizeof(header));
  if (!blocks.empty()) std::memcpy(out.data() + sizeof(header), blocks.data(), blocks.size_bytes());
  return out;
}

inline std::optional<std::vector<uint32_t>> Decode(std::span<const uint8_t> bytes, uint64_t identity, uint64_t code_size) {
  Header header;
  if (bytes.size() < sizeof(header)) return std::nullopt;
  std::memcpy(&header, bytes.data(), sizeof(header));
  if (std::memcmp(header.magic, kMagic, sizeof(kMagic)) != 0 || header.identity != identity) return std::nullopt;
  if (header.count > kMaxBlocks || bytes.size() != sizeof(header) + header.count * sizeof(uint32_t)) return std::nullopt;
  std::vector<uint32_t> blocks(header.count);
  if (header.count) std::memcpy(blocks.data(), bytes.data() + sizeof(header), header.count * sizeof(uint32_t));
  if (Checksum(blocks) != header.checksum) return std::nullopt;
  if (std::ranges::any_of(blocks, [&](uint32_t block) { return block >= code_size; })) return std::nullopt;
  return blocks;
}

// Earlier sessions first: they hold the startup in the order the game needs it.
inline std::vector<uint32_t> Merge(std::span<const uint32_t> kept, std::span<const uint32_t> recorded) {
  std::vector<uint32_t> out;
  std::unordered_set<uint32_t> seen;
  out.reserve(std::min(kMaxBlocks, kept.size() + recorded.size()));
  for (const auto list : {kept, recorded}) {
    for (const uint32_t block : list) {
      if (out.size() == kMaxBlocks) return out;
      if (seen.insert(block).second) out.push_back(block);
    }
  }
  return out;
}

} // namespace guest_blocks
