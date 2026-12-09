// Forward error correction for one video frame: a systematic Reed-Solomon code over GF(256) with a Cauchy matrix, so any
// `data` of the `data + parity` equally sized shards give the frame back. Pure.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sos::online::stream::fec {

inline constexpr size_t kMaxShards = 256;

namespace detail {

struct Tables {
  std::array<uint8_t, 512> exp{};
  std::array<uint8_t, 256> log{};
  std::array<std::array<uint8_t, 256>, 256> product{};  // a 1080p key frame costs millions of multiplications: one lookup each
  Tables() {
    unsigned x = 1;
    for (size_t i = 0; i < 255; ++i) {
      exp[i] = uint8_t(x);
      log[x] = uint8_t(i);
      x <<= 1;
      if (x & 0x100) x ^= 0x11d;
    }
    for (size_t i = 255; i < 512; ++i) exp[i] = exp[i - 255];
    for (size_t a = 1; a < 256; ++a) {
      for (size_t b = 1; b < 256; ++b) product[a][b] = exp[size_t(log[a]) + log[b]];
    }
  }
};

inline const Tables& GetTables() {
  static const Tables tables;
  return tables;
}

inline uint8_t Mul(uint8_t a, uint8_t b) {
  if (!a || !b) return 0;
  const Tables& t = GetTables();
  return t.exp[size_t(t.log[a]) + t.log[b]];
}

inline uint8_t Inv(uint8_t a) {
  const Tables& t = GetTables();
  return t.exp[255 - t.log[a]];
}

// Parity row j, data column i: 1 / (x_j + y_i) with y_i = i and x_j = data + j, all distinct.
inline uint8_t Coefficient(size_t data, size_t parity_index, size_t data_index) {
  return Inv(uint8_t((data + parity_index) ^ data_index));
}

// out ^= coefficient * in
inline void MulAdd(uint8_t coefficient, const uint8_t* in, uint8_t* out, size_t size) {
  if (coefficient == 0) return;
  if (coefficient == 1) {
    for (size_t i = 0; i < size; ++i) out[i] ^= in[i];
    return;
  }
  const uint8_t* row = GetTables().product[coefficient].data();
  for (size_t i = 0; i < size; ++i) out[i] ^= row[in[i]];
}

}  // namespace detail

// The most parity shards a frame of `data` shards can carry.
inline size_t MaxParity(size_t data) { return data >= kMaxShards ? 0 : kMaxShards - data; }

// `data` holds the data shards, all of `size` bytes. Gives `parity` shards of the same size; false when the counts do not fit.
inline bool Encode(const std::vector<std::vector<uint8_t>>& data, size_t parity, size_t size,
                   std::vector<std::vector<uint8_t>>& out) {
  out.clear();
  if (data.empty() || parity == 0 || data.size() + parity > kMaxShards) return false;
  for (const auto& shard : data) {
    if (shard.size() != size) return false;
  }
  out.assign(parity, std::vector<uint8_t>(size, 0));
  for (size_t j = 0; j < parity; ++j) {
    for (size_t i = 0; i < data.size(); ++i) {
      detail::MulAdd(detail::Coefficient(data.size(), j, i), data[i].data(), out[j].data(), size);
    }
  }
  return true;
}

// `shards` holds data shards then parity shards; an empty shard is missing, the others are `size` bytes. Fills every missing
// data shard. False when fewer than `data` shards are present.
inline bool Reconstruct(std::vector<std::vector<uint8_t>>& shards, size_t data, size_t size) {
  if (data == 0 || shards.size() <= data || shards.size() > kMaxShards) return false;
  const size_t parity = shards.size() - data;
  std::vector<size_t> missing;
  for (size_t i = 0; i < data; ++i) {
    if (shards[i].empty()) missing.push_back(i);
  }
  if (missing.empty()) return true;
  std::vector<size_t> rows;
  for (size_t j = 0; j < parity && rows.size() < missing.size(); ++j) {
    if (shards[data + j].size() == size) rows.push_back(j);
  }
  if (rows.size() < missing.size()) return false;

  const size_t m = missing.size();
  std::vector<std::vector<uint8_t>> rhs(m);
  std::vector<std::vector<uint8_t>> matrix(m, std::vector<uint8_t>(m));
  for (size_t r = 0; r < m; ++r) {
    rhs[r] = shards[data + rows[r]];
    for (size_t i = 0; i < data; ++i) {
      if (!shards[i].empty()) detail::MulAdd(detail::Coefficient(data, rows[r], i), shards[i].data(), rhs[r].data(), size);
    }
    for (size_t u = 0; u < m; ++u) matrix[r][u] = detail::Coefficient(data, rows[r], missing[u]);
  }

  for (size_t col = 0; col < m; ++col) {
    size_t pivot = col;
    while (pivot < m && matrix[pivot][col] == 0) ++pivot;
    if (pivot == m) return false;
    std::swap(matrix[pivot], matrix[col]);
    std::swap(rhs[pivot], rhs[col]);
    const uint8_t scale = detail::Inv(matrix[col][col]);
    for (size_t u = 0; u < m; ++u) matrix[col][u] = detail::Mul(matrix[col][u], scale);
    for (size_t i = 0; i < size; ++i) rhs[col][i] = detail::Mul(rhs[col][i], scale);
    for (size_t r = 0; r < m; ++r) {
      if (r == col || matrix[r][col] == 0) continue;
      const uint8_t factor = matrix[r][col];
      for (size_t u = 0; u < m; ++u) matrix[r][u] ^= detail::Mul(matrix[col][u], factor);
      detail::MulAdd(factor, rhs[col].data(), rhs[r].data(), size);
    }
  }
  for (size_t u = 0; u < m; ++u) shards[missing[u]] = std::move(rhs[u]);
  return true;
}

}  // namespace sos::online::stream::fec
