#include "kvstore/kvstore.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <vector>

#include "record.h"

namespace kvstore {
namespace {

std::string Errno(const std::string& what) {
  return what + ": " + std::strerror(errno);
}

// Writes the whole buffer, retrying on short writes and EINTR.
bool WriteFully(int fd, const char* data, std::size_t length) {
  std::size_t written = 0;
  while (written < length) {
    const ssize_t n = ::write(fd, data + written, length - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    written += static_cast<std::size_t>(n);
  }
  return true;
}

bool ReadFullyAt(int fd, char* out, std::size_t length, off_t offset) {
  std::size_t read_bytes = 0;
  while (read_bytes < length) {
    const ssize_t n = ::pread(fd, out + read_bytes, length - read_bytes,
                              offset + static_cast<off_t>(read_bytes));
    if (n == 0) return false;  // short file: the record is not all there
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    read_bytes += static_cast<std::size_t>(n);
  }
  return true;
}

bool ParseSegmentId(const std::string& name, std::uint32_t* id) {
  if (name.size() < 6) return false;
  if (name.compare(name.size() - 5, 5, ".data") != 0) return false;
  const std::string stem = name.substr(0, name.size() - 5);
  if (stem.empty() ||
      !std::all_of(stem.begin(), stem.end(),
                   [](unsigned char c) { return std::isdigit(c) != 0; })) {
    return false;
  }
  *id = static_cast<std::uint32_t>(std::stoul(stem));
  return true;
}

std::string SegmentName(std::uint32_t id) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%010u.data", id);
  return buffer;
}

// fsync the directory so a newly created segment survives a power cut.
// Creating a file is not durable until its parent directory is synced.
bool SyncDirectory(const std::string& dir) {
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return false;
  const bool ok = ::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

constexpr std::size_t kMaxOpenSegments = 64;

// Present only between the end of a merge and the end of its clean-up.
constexpr char kMergeMark[] = "merge.done";

}  // namespace

Store::~Store() {
  if (write_fd_ >= 0) {
    if (dirty_) ::fsync(write_fd_);
    ::close(write_fd_);
  }
  read_segments_.clear();
}

std::string Store::SegmentPath(std::uint32_t id) const {
  return dir_ + "/" + SegmentName(id);
}

Status Store::Open(const std::string& directory, const Options& options,
                   std::unique_ptr<Store>* out) {
  if (::mkdir(directory.c_str(), 0755) != 0 && errno != EEXIST) {
    return Status::Error(Errno("create " + directory));
  }
  std::unique_ptr<Store> store(new Store());
  store->dir_ = directory;
  store->options_ = options;
  if (Status status = store->LoadDirectory(); !status) return status;
  store->last_sync_ms_ = NowMillis();
  *out = std::move(store);
  return Status::Ok();
}

// The merged segments leave tombstones out, so deleting the old segments one
// at a time is not safe by itself: die after removing the one that holds a
// tombstone and before removing the one that holds the value it cancelled, and
// the value is back. The mark makes the switch a single step. Until the rename
// lands, every old segment is still there; after it, all of them are garbage
// and the next Open() finishes deleting them before reading anything.
Status Store::WriteMergeMark(const std::vector<std::uint32_t>& sealed) {
  std::string text;
  for (const std::uint32_t id : sealed) text += SegmentName(id) + "\n";
  const std::string path = dir_ + "/" + kMergeMark;
  const std::string temporary = path + ".tmp";
  const int fd =
      ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return Status::Error(Errno("open " + temporary));
  const bool written =
      WriteFully(fd, text.data(), text.size()) && ::fsync(fd) == 0;
  ::close(fd);
  if (!written || ::rename(temporary.c_str(), path.c_str()) != 0) {
    return Status::Error(Errno("write " + path));
  }
  if (!SyncDirectory(dir_)) return Status::Error(Errno("sync " + dir_));
  return Status::Ok();
}

Status Store::FinishInterruptedMerge() {
  const std::string path = dir_ + "/" + kMergeMark;
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) {
    return errno == ENOENT ? Status::Ok() : Status::Error(Errno("open " + path));
  }
  struct stat info {};
  std::string text;
  bool read = ::fstat(fd, &info) == 0;
  if (read) {
    text.resize(static_cast<std::size_t>(info.st_size));
    read = ReadFullyAt(fd, text.data(), text.size(), 0);
  }
  ::close(fd);
  if (!read) return Status::Error(Errno("read " + path));

  for (std::size_t at = 0; at < text.size();) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    const std::string name = text.substr(at, end - at);
    std::uint32_t id = 0;
    if (ParseSegmentId(name, &id) &&
        ::unlink((dir_ + "/" + name).c_str()) != 0 && errno != ENOENT) {
      return Status::Error(Errno("unlink " + name));
    }
    at = end + 1;
  }
  SyncDirectory(dir_);
  if (::unlink(path.c_str()) != 0) return Status::Error(Errno("unlink " + path));
  SyncDirectory(dir_);
  return Status::Ok();
}

Status Store::LoadDirectory() {
  if (Status status = FinishInterruptedMerge(); !status) return status;
  DIR* dir = ::opendir(dir_.c_str());
  if (dir == nullptr) return Status::Error(Errno("open " + dir_));
  std::vector<std::uint32_t> ids;
  while (dirent* entry = ::readdir(dir)) {
    std::uint32_t id = 0;
    if (ParseSegmentId(entry->d_name, &id)) ids.push_back(id);
  }
  ::closedir(dir);
  std::sort(ids.begin(), ids.end());

  for (const std::uint32_t id : ids) {
    if (Status status = ReplaySegment(id, SegmentPath(id)); !status) {
      return status;
    }
    ++recovery_.segments_scanned;
  }

  // Tombstones are kept in the index during replay so that a delete can beat
  // an older value in a lower-numbered segment. Drop them now.
  for (auto it = index_.begin(); it != index_.end();) {
    it = (it->second.value_size == kTombstone) ? index_.erase(it)
                                               : std::next(it);
  }
  recovery_.live_keys = index_.size();

  next_segment_id_ = ids.empty() ? 1 : ids.back() + 1;
  // Append to the last segment if it still has room, otherwise start a new one.
  if (!ids.empty() && segment_bytes_[ids.back()] < options_.max_segment_bytes) {
    return OpenWritableSegment(ids.back());
  }
  return OpenWritableSegment(TakeSegmentId());
}

Status Store::ReplaySegment(std::uint32_t id, const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return Status::Error(Errno("open " + path));

  struct stat info {};
  if (::fstat(fd, &info) != 0) {
    ::close(fd);
    return Status::Error(Errno("stat " + path));
  }
  const std::uint64_t size = static_cast<std::uint64_t>(info.st_size);

  std::uint64_t offset = 0;
  std::string header(kHeaderSize, '\0');
  std::string payload;
  bool torn = false;

  while (offset + kHeaderSize <= size) {
    if (!ReadFullyAt(fd, header.data(), kHeaderSize,
                     static_cast<off_t>(offset))) {
      torn = true;
      break;
    }
    const std::uint32_t crc = GetU32(header.data());
    const std::uint64_t seq = GetU64(header.data() + 4);
    const std::uint32_t key_size = GetU32(header.data() + 12);
    const std::uint32_t value_field = GetU32(header.data() + 16);
    const bool tombstone = value_field == kTombstone;
    const std::uint32_t value_size = tombstone ? 0 : value_field;

    // Guard against a corrupt header before trusting the lengths.
    if (key_size == 0 || key_size > options_.max_key_bytes ||
        value_size > options_.max_value_bytes) {
      torn = true;
      break;
    }
    const std::uint64_t record_size =
        static_cast<std::uint64_t>(kHeaderSize) + key_size + value_size;
    if (offset + record_size > size) {
      torn = true;
      break;
    }

    payload.resize(kHeaderSize - 4 + key_size + value_size);
    if (!ReadFullyAt(fd, payload.data(), payload.size(),
                     static_cast<off_t>(offset + 4))) {
      torn = true;
      break;
    }
    if (Crc32c(payload.data(), payload.size()) != crc) {
      torn = true;
      break;
    }

    std::string key(payload.data() + (kHeaderSize - 4), key_size);
    Entry entry;
    entry.segment_id = id;
    entry.value_offset = offset + kHeaderSize + key_size;
    entry.value_size = tombstone ? kTombstone : value_size;
    entry.timestamp = seq;
    entry.record_size = static_cast<std::uint32_t>(record_size);

    // Sequence numbers, not file order, decide which record wins: compaction
    // copies old records into new segments, so a higher segment id does not
    // mean a newer write.
    auto it = index_.find(key);
    if (it == index_.end()) {
      index_.emplace(std::move(key), entry);
    } else if (seq >= it->second.timestamp) {
      dead_bytes_ += it->second.record_size;
      it->second = entry;
    } else {
      dead_bytes_ += record_size;
    }
    if (seq >= next_seq_) next_seq_ = seq + 1;

    offset += record_size;
    ++recovery_.records_read;
  }

  ::close(fd);

  if (offset < size) {
    // Everything from `offset` on is a record that never finished being
    // written. Cutting it off is what makes the next append safe.
    if (::truncate(path.c_str(), static_cast<off_t>(offset)) != 0) {
      return Status::Error(Errno("truncate " + path));
    }
    recovery_.truncated_bytes += size - offset;
    recovery_.truncated = true;
    (void)torn;
  }
  segment_bytes_[id] = offset;
  return Status::Ok();
}

Status Store::OpenWritableSegment(std::uint32_t id) {
  const std::string path = SegmentPath(id);
  const bool fresh = ::access(path.c_str(), F_OK) != 0;
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd < 0) return Status::Error(Errno("open " + path));
  if (write_fd_ >= 0) {
    if (dirty_) ::fsync(write_fd_);
    ::close(write_fd_);
  }
  write_fd_ = fd;
  active_segment_ = id;
  active_offset_ = segment_bytes_.count(id) ? segment_bytes_[id] : 0;
  segment_bytes_[id] = active_offset_;
  if (fresh) SyncDirectory(dir_);
  return Status::Ok();
}

Status Store::RollSegmentIfNeeded(std::uint64_t incoming_bytes) {
  if (active_offset_ + incoming_bytes <= options_.max_segment_bytes) {
    return Status::Ok();
  }
  return OpenWritableSegment(TakeSegmentId());
}

Segment::~Segment() {
  if (fd >= 0) ::close(fd);
}

std::shared_ptr<Segment> Store::SegmentFor(std::uint32_t segment_id) {
  std::lock_guard<std::mutex> guard(fd_mutex_);
  auto it = read_segments_.find(segment_id);
  if (it != read_segments_.end()) return it->second;
  // Bounded, or a store with many segments runs the process out of file
  // descriptors. A reader still using an evicted segment keeps it open.
  if (read_segments_.size() >= kMaxOpenSegments) {
    read_segments_.erase(read_segments_.begin());
  }
  const int fd = ::open(SegmentPath(segment_id).c_str(), O_RDONLY);
  if (fd < 0) return nullptr;
  auto segment = std::make_shared<Segment>(fd);
  read_segments_[segment_id] = segment;
  return segment;
}

Status Store::MaybeSyncLocked() {
  switch (options_.sync) {
    case Sync::kAlways:
      // Handled by Durable() after the write lock is released, so that
      // concurrent writers can share one flush instead of queueing behind
      // each other's device round trips.
      if (options_.group_commit) break;
      if (::fsync(write_fd_) != 0) return Status::Error(Errno("fsync"));
      {
        std::lock_guard<std::mutex> guard(sync_mutex_);
        durable_seq_ = appended_seq_;
        ++flushes_;
        ++flushed_writes_;
      }
      dirty_ = false;
      break;
    case Sync::kInterval: {
      const std::uint64_t now = NowMillis();
      if (now - last_sync_ms_ >= options_.sync_interval_ms) {
        if (::fsync(write_fd_) != 0) return Status::Error(Errno("fsync"));
        last_sync_ms_ = now;
        dirty_ = false;
      }
      break;
    }
    case Sync::kOs:
      break;
  }
  return Status::Ok();
}

Status Store::AppendRecord(std::string_view key, std::string_view value,
                           bool tombstone, Entry* entry) {
  if (key.empty() || key.size() > options_.max_key_bytes) {
    return Status::Error("key size out of range");
  }
  if (!tombstone && value.size() > options_.max_value_bytes) {
    return Status::Error("value size out of range");
  }
  std::string buffer;
  const std::uint64_t seq = next_seq_++;
  EncodeRecord(&buffer, seq, key, value, tombstone);
  if (Status status = RollSegmentIfNeeded(buffer.size()); !status) {
    return status;
  }
  if (!WriteFully(write_fd_, buffer.data(), buffer.size())) {
    return Status::Error(Errno("append"));
  }
  dirty_ = true;

  entry->segment_id = active_segment_;
  entry->value_offset = active_offset_ + kHeaderSize + key.size();
  entry->value_size = tombstone ? kTombstone
                                : static_cast<std::uint32_t>(value.size());
  entry->timestamp = seq;
  entry->record_size = static_cast<std::uint32_t>(buffer.size());

  active_offset_ += buffer.size();
  segment_bytes_[active_segment_] = active_offset_;
  {
    std::lock_guard<std::mutex> guard(sync_mutex_);
    appended_seq_ = seq;
  }
  return MaybeSyncLocked();
}

// Wait until the log is durable up to `seq`.
//
// The thread that finds no flush running becomes the leader. It reads how far
// the log has been appended, fsyncs once outside the lock so other writers can
// keep appending meanwhile, then publishes that mark and wakes everyone. A
// writer whose sequence is at or below the mark is durable and returns without
// a flush of its own, which is the entire point: under load, one device round
// trip covers a whole batch of writes.
Status Store::Durable(std::uint64_t seq) {
  std::unique_lock<std::mutex> guard(sync_mutex_);
  while (durable_seq_ < seq) {
    if (flushing_) {
      sync_cv_.wait(guard);
      continue;
    }
    flushing_ = true;
    const std::uint64_t target = appended_seq_;
    const int fd = write_fd_;
    guard.unlock();
    const bool ok = ::fsync(fd) == 0;
    guard.lock();
    flushing_ = false;
    if (ok) {
      // Count the batch before moving the mark, so the average reflects how
      // many writers this one flush covered.
      flushed_writes_ += target - durable_seq_;
      ++flushes_;
      if (target > durable_seq_) durable_seq_ = target;
      // dirty_ is deliberately left alone here. Every other site that touches
      // it holds the write lock; this one holds sync_mutex_ instead, which is
      // a data race, and clearing it from here is also wrong: a writer that
      // appends while this fsync is in flight is not covered by it, so saying
      // "nothing to flush" could let the destructor skip the final fsync and
      // drop that write. Durability is tracked by durable_seq_, which is
      // exact; dirty_ stays a conservative write-lock-side hint, and the worst
      // it costs is one redundant fsync at close or at a segment roll.
    }
    sync_cv_.notify_all();
    if (!ok) return Status::Error(Errno("fsync"));
  }
  return Status::Ok();
}

Status Store::Put(std::string_view key, std::string_view value) {
  std::uint64_t seq = 0;
  {
    std::unique_lock<RwLock> lock(mutex_);
    Entry entry;
    if (Status status = AppendRecord(key, value, false, &entry); !status) {
      return status;
    }
    seq = entry.timestamp;
    const std::string key_copy(key);
    auto it = index_.find(key_copy);
    if (it == index_.end()) {
      index_.emplace(key_copy, entry);
    } else {
      dead_bytes_ += it->second.record_size;
      it->second = entry;
    }
  }
  if (options_.sync == Sync::kAlways && options_.group_commit) {
    return Durable(seq);
  }
  return Status::Ok();
}

Status Store::Delete(std::string_view key, bool* existed) {
  std::unique_lock<RwLock> lock(mutex_);
  const std::string key_copy(key);
  auto it = index_.find(key_copy);
  if (existed != nullptr) *existed = it != index_.end();
  if (it == index_.end()) return Status::Ok();

  Entry entry;
  if (Status status = AppendRecord(key, {}, true, &entry); !status) {
    return status;
  }
  // Both the old record and the tombstone are garbage once compaction runs.
  dead_bytes_ += it->second.record_size + entry.record_size;
  index_.erase(it);
  const std::uint64_t seq = entry.timestamp;
  lock.unlock();
  if (options_.sync == Sync::kAlways && options_.group_commit) {
    return Durable(seq);
  }
  return Status::Ok();
}

std::optional<std::string> Store::Get(std::string_view key) {
  Entry entry;
  std::shared_ptr<Segment> segment;
  {
    // Hold the lock just long enough to copy the index entry and take a
    // reference to the segment. The read itself happens unlocked.
    std::shared_lock<RwLock> lock(mutex_);
    auto it = index_.find(std::string(key));
    if (it == index_.end() || it->second.value_size == kTombstone) {
      return std::nullopt;
    }
    entry = it->second;
    segment = SegmentFor(entry.segment_id);
  }
  if (segment == nullptr) return std::nullopt;
  std::string value(entry.value_size, '\0');
  if (!ReadFullyAt(segment->fd, value.data(), value.size(),
                   static_cast<off_t>(entry.value_offset))) {
    return std::nullopt;
  }
  return value;
}

std::vector<std::string> Store::Keys() {
  std::shared_lock<RwLock> lock(mutex_);
  std::vector<std::string> keys;
  keys.reserve(index_.size());
  for (const auto& [key, entry] : index_) {
    if (entry.value_size != kTombstone) keys.push_back(key);
  }
  return keys;
}

Stats Store::GetStats() {
  std::shared_lock<RwLock> lock(mutex_);
  Stats stats;
  stats.live_keys = index_.size();
  stats.segments = segment_bytes_.size();
  for (const auto& [id, bytes] : segment_bytes_) stats.bytes_on_disk += bytes;
  stats.dead_bytes = dead_bytes_;
  {
    std::lock_guard<std::mutex> guard(sync_mutex_);
    stats.flushes = flushes_;
    stats.writes_per_flush =
        flushes_ ? static_cast<double>(flushed_writes_) / flushes_ : 0.0;
  }
  return stats;
}

Status Store::SyncNow() {
  std::unique_lock<RwLock> lock(mutex_);
  if (write_fd_ >= 0 && ::fsync(write_fd_) != 0) {
    return Status::Error(Errno("fsync"));
  }
  dirty_ = false;
  last_sync_ms_ = NowMillis();
  return Status::Ok();
}

Status Store::Compact() {
  // Step 1: seal the current segment, briefly holding the write lock. Every
  // segment below the new active one is now immutable, so the rest of the
  // merge can run while readers and writers carry on.
  std::vector<std::uint32_t> sealed;
  std::vector<std::pair<std::string, Entry>> snapshot;
  std::uint64_t dead_at_seal = 0;
  {
    std::unique_lock<RwLock> lock(mutex_);
    if (Status status = OpenWritableSegment(TakeSegmentId()); !status) {
      return status;
    }
    for (const auto& [id, bytes] : segment_bytes_) {
      if (id < active_segment_ && bytes > 0) sealed.push_back(id);
    }
    if (sealed.empty()) return Status::Ok();
    for (const auto& [key, entry] : index_) {
      if (entry.segment_id < active_segment_) snapshot.emplace_back(key, entry);
    }
    dead_at_seal = dead_bytes_;
  }

  // In file order, so the old segments are read front to back, one at a time.
  std::sort(snapshot.begin(), snapshot.end(), [](const auto& a, const auto& b) {
    return std::tie(a.second.segment_id, a.second.value_offset) <
           std::tie(b.second.segment_id, b.second.value_offset);
  });

  // Step 2: copy the live records into fresh segments, without the lock.
  // Each copy keeps its original sequence number, so a write that lands
  // during the merge still wins on recovery.
  std::uint32_t merge_id = 0;
  std::uint64_t merge_offset = 0;
  int merge_fd = -1;
  std::vector<std::uint32_t> written_segments;
  std::vector<std::pair<std::string, Entry>> relocated;

  auto close_merge = [&]() -> Status {
    if (merge_fd < 0) return Status::Ok();
    const bool ok = ::fsync(merge_fd) == 0;
    ::close(merge_fd);
    merge_fd = -1;
    return ok ? Status::Ok() : Status::Error(Errno("fsync merge segment"));
  };
  auto open_merge = [&]() -> Status {
    if (Status status = close_merge(); !status) return status;
    {
      // A writer may roll to a new segment while this runs, so the id has to
      // be taken, not predicted.
      std::unique_lock<RwLock> lock(mutex_);
      merge_id = TakeSegmentId();
    }
    const int fd = ::open(SegmentPath(merge_id).c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return Status::Error(Errno("open merge segment"));
    merge_fd = fd;
    merge_offset = 0;
    written_segments.push_back(merge_id);
    return Status::Ok();
  };
  // Nothing has been published yet, so giving up only means removing the
  // copies. The old segments are untouched and still what the index points at.
  auto abandon = [&](Status status) {
    if (merge_fd >= 0) ::close(merge_fd);
    for (const std::uint32_t id : written_segments) {
      ::unlink(SegmentPath(id).c_str());
    }
    return status;
  };
  if (Status status = open_merge(); !status) return abandon(status);

  std::string buffer;
  for (const auto& [key, entry] : snapshot) {
    if (entry.value_size == kTombstone) continue;
    const std::shared_ptr<Segment> source = SegmentFor(entry.segment_id);
    // A live record that cannot be read must stop the merge. Skipping it
    // would leave it out of the new segments and then delete the only copy.
    if (source == nullptr) {
      return abandon(Status::Error(Errno("open segment to merge")));
    }
    std::string value(entry.value_size, '\0');
    if (!ReadFullyAt(source->fd, value.data(), value.size(),
                     static_cast<off_t>(entry.value_offset))) {
      return abandon(Status::Error("merge: cannot read a live record"));
    }
    EncodeRecord(&buffer, entry.timestamp, key, value, false);
    if (merge_offset + buffer.size() > options_.max_segment_bytes) {
      if (Status status = open_merge(); !status) return abandon(status);
    }
    if (!WriteFully(merge_fd, buffer.data(), buffer.size())) {
      return abandon(Status::Error(Errno("write merge segment")));
    }
    Entry moved = entry;
    moved.segment_id = merge_id;
    moved.value_offset = merge_offset + kHeaderSize + key.size();
    moved.record_size = static_cast<std::uint32_t>(buffer.size());
    relocated.emplace_back(key, moved);
    merge_offset += buffer.size();
  }
  if (Status status = close_merge(); !status) return abandon(status);
  SyncDirectory(dir_);
  if (Status status = WriteMergeMark(sealed); !status) return abandon(status);

  // Step 3: publish. Only keys whose sequence number is unchanged are
  // repointed; anything rewritten during the merge already lives in a newer
  // segment and is left alone.
  {
    std::unique_lock<RwLock> lock(mutex_);
    for (const auto& [key, moved] : relocated) {
      auto it = index_.find(key);
      if (it != index_.end() && it->second.timestamp == moved.timestamp) {
        it->second = moved;
      }
    }
    std::lock_guard<std::mutex> fds(fd_mutex_);
    for (const std::uint32_t id : sealed) {
      // Dropping the cache entry does not close the descriptor while a
      // reader still holds it; the file is unlinked now and the descriptor
      // goes away with the last reference.
      read_segments_.erase(id);
      ::unlink(SegmentPath(id).c_str());
      segment_bytes_.erase(id);
    }
    for (const std::uint32_t id : written_segments) {
      struct stat info {};
      if (::stat(SegmentPath(id).c_str(), &info) == 0) {
        segment_bytes_[id] = static_cast<std::uint64_t>(info.st_size);
      }
    }
    // Only what was dead when the segments were sealed is gone. Anything
    // overwritten since then left its merged copy behind.
    dead_bytes_ -= dead_at_seal;
  }
  SyncDirectory(dir_);
  ::unlink((dir_ + "/" + kMergeMark).c_str());
  SyncDirectory(dir_);
  return Status::Ok();
}

}  // namespace kvstore
