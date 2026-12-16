// On-disk record format.
//
//   0        4            12        16        20
//   +--------+------------+---------+---------+---------+-----------+
//   | crc32c | timestamp  | key_len | val_len |   key   |   value   |
//   +--------+------------+---------+---------+---------+-----------+
//
// The checksum covers every byte after itself, so a record that was half
// written when the process died fails the check and is discarded on recovery.
// A delete is a record whose val_len is kTombstone.
#ifndef KVSTORE_RECORD_H
#define KVSTORE_RECORD_H

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace kvstore {

inline constexpr std::uint32_t kHeaderSize = 20;
inline constexpr std::uint32_t kTombstone = 0xFFFFFFFFu;

// CRC-32C (Castagnoli). Table driven so the build needs no SSE4.2.
std::uint32_t Crc32c(const void* data, std::size_t length,
                     std::uint32_t seed = 0);

inline void PutU32(char* p, std::uint32_t v) { std::memcpy(p, &v, 4); }
inline void PutU64(char* p, std::uint64_t v) { std::memcpy(p, &v, 8); }
inline std::uint32_t GetU32(const char* p) {
  std::uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
inline std::uint64_t GetU64(const char* p) {
  std::uint64_t v;
  std::memcpy(&v, p, 8);
  return v;
}

// Builds a complete record into `out`, which is resized to fit.
void EncodeRecord(std::string* out, std::uint64_t timestamp,
                  std::string_view key, std::string_view value,
                  bool tombstone);

std::uint64_t NowMillis();

}  // namespace kvstore

#endif  // KVSTORE_RECORD_H
