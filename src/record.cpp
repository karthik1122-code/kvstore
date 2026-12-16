#include "record.h"

#include <array>
#include <chrono>

namespace kvstore {
namespace {

// Castagnoli polynomial, reflected.
constexpr std::uint32_t kPoly = 0x82F63B78u;

std::array<std::uint32_t, 256> BuildTable() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1u) ? (crc >> 1) ^ kPoly : (crc >> 1);
    }
    table[i] = crc;
  }
  return table;
}

const std::array<std::uint32_t, 256>& Table() {
  static const std::array<std::uint32_t, 256> table = BuildTable();
  return table;
}

}  // namespace

std::uint32_t Crc32c(const void* data, std::size_t length,
                     std::uint32_t seed) {
  const auto& table = Table();
  const auto* bytes = static_cast<const unsigned char*>(data);
  std::uint32_t crc = ~seed;
  for (std::size_t i = 0; i < length; ++i) {
    crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
  }
  return ~crc;
}

void EncodeRecord(std::string* out, std::uint64_t timestamp,
                  std::string_view key, std::string_view value,
                  bool tombstone) {
  const std::uint32_t value_length =
      tombstone ? kTombstone : static_cast<std::uint32_t>(value.size());
  const std::size_t payload = tombstone ? 0 : value.size();
  out->resize(kHeaderSize + key.size() + payload);
  char* p = out->data();
  PutU64(p + 4, timestamp);
  PutU32(p + 12, static_cast<std::uint32_t>(key.size()));
  PutU32(p + 16, value_length);
  std::memcpy(p + kHeaderSize, key.data(), key.size());
  if (!tombstone && !value.empty()) {
    std::memcpy(p + kHeaderSize + key.size(), value.data(), value.size());
  }
  // The checksum covers the header after the crc field plus the payload.
  const std::uint32_t crc = Crc32c(p + 4, out->size() - 4);
  PutU32(p, crc);
}

std::uint64_t NowMillis() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(
      duration_cast<milliseconds>(system_clock::now().time_since_epoch())
          .count());
}

}  // namespace kvstore
