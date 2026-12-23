// The store, exposed to the browser. The page keeps the "disk" (site/disk.js),
// so killing this instance and starting another one is a real crash and a real
// recovery: nothing here knows it happened until Open() replays the log.
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "kvstore/kvstore.h"

namespace {
std::unique_ptr<kvstore::Store> store;
std::string reply;

const char* Say(std::string text) {
  reply = std::move(text);
  return reply.c_str();
}
}  // namespace

#define EXPORT(name) extern "C" __attribute__((export_name(#name)))

EXPORT(alloc) char* alloc(std::size_t size) { return static_cast<char*>(std::malloc(size)); }
EXPORT(release) void release(char* p) { std::free(p); }

// Returns "" on success, otherwise the store's own error message.
EXPORT(kv_open) const char* kv_open(std::uint32_t max_segment_bytes) {
  store.reset();
  kvstore::Options options;
  options.sync = kvstore::Sync::kAlways;
  options.group_commit = false;  // one writer in a page: nobody to share with
  options.max_segment_bytes = max_segment_bytes;
  return Say(kvstore::Store::Open("/data", options, &store).message());
}

EXPORT(kv_put) const char* kv_put(const char* key, const char* value) {
  return Say(store->Put(key, value).message());
}

EXPORT(kv_get) const char* kv_get(const char* key) {
  const auto value = store->Get(key);
  return value ? Say("=" + *value) : Say("");
}

EXPORT(kv_delete) const char* kv_delete(const char* key) {
  return Say(store->Delete(key).message());
}

EXPORT(kv_compact) const char* kv_compact() { return Say(store->Compact().message()); }

EXPORT(kv_stats) const char* kv_stats() {
  const kvstore::Stats s = store->GetStats();
  const kvstore::RecoveryReport& r = store->recovery();
  char text[320];
  std::snprintf(text, sizeof(text),
                "{\"live\":%llu,\"segments\":%llu,\"bytes\":%llu,\"dead\":%llu,"
                "\"scanned\":%llu,\"read\":%llu,\"recovered\":%llu,\"truncated\":%llu}",
                (unsigned long long)s.live_keys, (unsigned long long)s.segments,
                (unsigned long long)s.bytes_on_disk, (unsigned long long)s.dead_bytes,
                (unsigned long long)r.segments_scanned, (unsigned long long)r.records_read,
                (unsigned long long)r.live_keys, (unsigned long long)r.truncated_bytes);
  return Say(text);
}
