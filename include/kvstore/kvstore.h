// kvstore — a crash-safe, log-structured key-value store.
//
// Writes append to a segment file and are indexed in memory, so a put costs
// one sequential write and a get costs one disk read. The on-disk log is the
// only source of truth: the index is rebuilt from it on open.
#ifndef KVSTORE_KVSTORE_H
#define KVSTORE_KVSTORE_H

#include <cstdint>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include "kvstore/rwlock.h"
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kvstore {

// When the store asks the kernel to put bytes on the platter.
//
// The choice is a durability/throughput trade and the caller has to make it;
// there is no setting that is both fast and safe against power loss.
enum class Sync {
  // Never fsync. Survives a process crash (the kernel still has the page
  // cache) but a machine that loses power can lose recent writes.
  kOs,
  // fsync every write. Survives power loss. Costs a device round trip per put.
  kAlways,
  // fsync when a write has been pending for more than `sync_interval_ms`.
  // Bounds the loss window in time rather than eliminating it.
  kInterval,
};

struct Options {
  Sync sync = Sync::kOs;
  // Batch concurrent writers into one fsync. Only consulted when
  // sync == kAlways, where it is the difference between one device round
  // trip per write and one per batch. Off, every writer pays for its own.
  bool group_commit = true;
  // Only consulted when sync == kInterval.
  std::uint64_t sync_interval_ms = 1000;
  // A segment is closed and a new one started once it passes this size.
  std::uint64_t max_segment_bytes = 64ull * 1024 * 1024;
  // Reject keys or values larger than this, so a corrupt header can never
  // make recovery try to allocate an absurd buffer.
  std::uint32_t max_key_bytes = 64 * 1024;
  std::uint32_t max_value_bytes = 16ull * 1024 * 1024;
};

// What recovery found when the store was opened.
struct RecoveryReport {
  std::uint64_t segments_scanned = 0;
  std::uint64_t records_read = 0;
  std::uint64_t live_keys = 0;
  // Bytes dropped from the tail of the last segment because the record there
  // was torn: a crash mid-append leaves a partial record, which is expected
  // and not an error.
  std::uint64_t truncated_bytes = 0;
  bool truncated = false;
};

struct Stats {
  // How many writes the last fsync made durable, averaged. 1.0 means every
  // writer paid for its own flush; higher means they shared.
  double writes_per_flush = 0;
  std::uint64_t flushes = 0;
  std::uint64_t live_keys = 0;
  std::uint64_t segments = 0;
  std::uint64_t bytes_on_disk = 0;
  // Bytes held by records that have been overwritten or deleted. Compaction
  // reclaims these.
  std::uint64_t dead_bytes = 0;
};

class Status {
 public:
  Status() = default;
  static Status Ok() { return Status(); }
  static Status Error(std::string message) { return Status(std::move(message)); }

  bool ok() const { return message_.empty(); }
  const std::string& message() const { return message_; }
  explicit operator bool() const { return ok(); }

 private:
  explicit Status(std::string message) : message_(std::move(message)) {}
  std::string message_;
};

// Owns one open segment file. Readers keep a shared_ptr for the duration of
// a read, so compaction can retire a segment while a read is in flight: the
// descriptor closes when the last reader lets go.
struct Segment {
  explicit Segment(int descriptor) : fd(descriptor) {}
  ~Segment();
  Segment(const Segment&) = delete;
  Segment& operator=(const Segment&) = delete;
  int fd = -1;
};

class Store {
 public:
  // Opens the store in `directory`, creating it if needed, and rebuilds the
  // in-memory index by replaying the log.
  static Status Open(const std::string& directory, const Options& options,
                     std::unique_ptr<Store>* out);

  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  // Durably associates `value` with `key`. On return with an ok status under
  // Sync::kAlways, the write has reached the device.
  Status Put(std::string_view key, std::string_view value);

  // Returns the value for `key`, or nullopt if it is absent or deleted.
  // Safe to call concurrently from many threads.
  std::optional<std::string> Get(std::string_view key);

  // Removes `key` by appending a tombstone. Returns false if it was absent.
  Status Delete(std::string_view key, bool* existed = nullptr);

  // Rewrites live records into fresh segments and drops the old ones.
  // Readers are not blocked while the new segments are built.
  Status Compact();

  // Forces any buffered write to the device.
  Status SyncNow();

  std::vector<std::string> Keys();
  Stats GetStats();
  const RecoveryReport& recovery() const { return recovery_; }

 private:
  struct Entry {
    std::uint32_t segment_id;
    std::uint64_t value_offset;  // byte offset of the value within the segment
    std::uint32_t value_size;
    std::uint64_t timestamp;
    std::uint32_t record_size;  // whole record, for dead-byte accounting
  };

  Store() = default;

  Status LoadDirectory();
  Status ReplaySegment(std::uint32_t id, const std::string& path);
  Status OpenWritableSegment(std::uint32_t id);
  Status RollSegmentIfNeeded(std::uint64_t incoming_bytes);
  // Hands out a segment id nobody else will get. Caller holds mutex_.
  std::uint32_t TakeSegmentId() { return next_segment_id_++; }
  // Records on disk that the merge is complete and `sealed` can go.
  Status WriteMergeMark(const std::vector<std::uint32_t>& sealed);
  // Deletes whatever an interrupted merge had left to delete.
  Status FinishInterruptedMerge();
  Status AppendRecord(std::string_view key, std::string_view value,
                      bool tombstone, Entry* entry);
  Status MaybeSyncLocked();
  // Blocks until everything up to `seq` is on the device, flushing it here
  // if no other thread is already doing so.
  Status Durable(std::uint64_t seq);
  std::shared_ptr<Segment> SegmentFor(std::uint32_t segment_id);
  std::string SegmentPath(std::uint32_t id) const;

  std::string dir_;
  Options options_;
  RecoveryReport recovery_;

  // Guards the index and the write path. Readers hold it shared, and only
  // long enough to copy an index entry: the disk read happens after the lock
  // is released, so a slow read never blocks a write.
  RwLock mutex_;

  std::unordered_map<std::string, Entry> index_;
  // The segment cache is mutated by readers holding only a shared lock, so
  // it gets a lock of its own.
  std::mutex fd_mutex_;
  std::map<std::uint32_t, std::shared_ptr<Segment>> read_segments_;
  std::map<std::uint32_t, std::uint64_t> segment_bytes_;
  std::uint64_t dead_bytes_ = 0;

  int write_fd_ = -1;
  std::uint32_t active_segment_ = 0;
  // Writers and a running merge both create segments, so ids come from one
  // counter instead of being guessed from what is on disk.
  std::uint32_t next_segment_id_ = 1;
  std::uint64_t active_offset_ = 0;
  std::uint64_t last_sync_ms_ = 0;
  // Monotonic version stamp. Replay resolves duplicate keys by this rather
  // than by file order, because compaction moves old records into new files.
  std::uint64_t next_seq_ = 1;

  // Group commit. A writer appends under mutex_, then waits here. Whichever
  // writer finds no flush in progress becomes the leader: it notes how far
  // the log has been appended, fsyncs once, and publishes that mark. Every
  // writer whose sequence is at or below the mark is durable and returns,
  // however many of them there were.
  std::mutex sync_mutex_;
  std::condition_variable sync_cv_;
  std::uint64_t appended_seq_ = 0;
  std::uint64_t durable_seq_ = 0;
  bool flushing_ = false;
  std::uint64_t flushes_ = 0;
  std::uint64_t flushed_writes_ = 0;
  bool dirty_ = false;
};

}  // namespace kvstore

#endif  // KVSTORE_KVSTORE_H
