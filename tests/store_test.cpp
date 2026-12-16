#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <random>
#include <thread>
#include <vector>

#include "harness.h"
#include "kvstore/kvstore.h"

namespace fs = std::filesystem;
using kvstore::Options;
using kvstore::Store;
using kvstore::Sync;

namespace {

std::string TempDir(const std::string& label) {
  const fs::path path =
      fs::temp_directory_path() / ("kvstore-" + label + "-" +
                                   std::to_string(::getpid()) + "-" +
                                   std::to_string(std::rand()));
  fs::remove_all(path);
  return path.string();
}

std::unique_ptr<Store> OpenAt(const std::string& dir, Options options = {}) {
  std::unique_ptr<Store> store;
  const auto status = Store::Open(dir, options, &store);
  if (!status.ok()) {
    std::printf("    open failed: %s\n", status.message().c_str());
  }
  return store;
}

}  // namespace

TEST(PutGetDelete) {
  const std::string dir = TempDir("basic");
  auto store = OpenAt(dir);
  CHECK(store != nullptr);
  CHECK_OK(store->Put("alpha", "one"));
  CHECK_OK(store->Put("beta", "two"));
  CHECK_EQ(store->Get("alpha").value_or(""), std::string("one"));
  CHECK_EQ(store->Get("beta").value_or(""), std::string("two"));
  CHECK(!store->Get("missing").has_value());

  bool existed = false;
  CHECK_OK(store->Delete("alpha", &existed));
  CHECK(existed);
  CHECK(!store->Get("alpha").has_value());
  CHECK_OK(store->Delete("alpha", &existed));
  CHECK(!existed);
  fs::remove_all(dir);
}

TEST(OverwriteKeepsLatestValue) {
  const std::string dir = TempDir("overwrite");
  auto store = OpenAt(dir);
  for (int i = 0; i < 50; ++i) {
    CHECK_OK(store->Put("key", "value-" + std::to_string(i)));
  }
  CHECK_EQ(store->Get("key").value_or(""), std::string("value-49"));
  CHECK_EQ(store->Keys().size(), std::size_t{1});
  fs::remove_all(dir);
}

TEST(EmptyAndBinaryValues) {
  const std::string dir = TempDir("binary");
  auto store = OpenAt(dir);
  const std::string binary("a\0b\0\xff", 5);
  CHECK_OK(store->Put("empty", ""));
  CHECK_OK(store->Put("binary", binary));
  CHECK_EQ(store->Get("empty").value_or("x"), std::string(""));
  CHECK_EQ(store->Get("binary").value_or(""), binary);
  fs::remove_all(dir);
}

TEST(ReopenRebuildsIndexFromLog) {
  const std::string dir = TempDir("reopen");
  {
    auto store = OpenAt(dir);
    for (int i = 0; i < 500; ++i) {
      CHECK_OK(store->Put("k" + std::to_string(i), "v" + std::to_string(i)));
    }
    CHECK_OK(store->Delete("k7"));
    CHECK_OK(store->SyncNow());
  }
  auto reopened = OpenAt(dir);
  CHECK(reopened != nullptr);
  CHECK_EQ(reopened->Get("k499").value_or(""), std::string("v499"));
  CHECK(!reopened->Get("k7").has_value());
  CHECK_EQ(reopened->Keys().size(), std::size_t{499});
  CHECK(!reopened->recovery().truncated);
  fs::remove_all(dir);
}

TEST(TornTailRecordIsDiscarded) {
  const std::string dir = TempDir("torn");
  {
    auto store = OpenAt(dir);
    CHECK_OK(store->Put("good", "value"));
    CHECK_OK(store->SyncNow());
  }
  // Simulate a crash in the middle of an append: half a record at the tail.
  const std::string segment = dir + "/0000000001.data";
  const int fd = ::open(segment.c_str(), O_WRONLY | O_APPEND);
  CHECK(fd >= 0);
  const std::string partial = "\x11\x22\x33\x44\x55\x66\x77\x88\x99";
  CHECK(::write(fd, partial.data(), partial.size()) ==
        static_cast<ssize_t>(partial.size()));
  ::close(fd);

  auto reopened = OpenAt(dir);
  CHECK(reopened != nullptr);
  CHECK(reopened->recovery().truncated);
  CHECK_EQ(reopened->recovery().truncated_bytes, partial.size());
  CHECK_EQ(reopened->Get("good").value_or(""), std::string("value"));
  // The store must be writable again right after recovery.
  CHECK_OK(reopened->Put("after", "recovery"));
  CHECK_EQ(reopened->Get("after").value_or(""), std::string("recovery"));
  fs::remove_all(dir);
}

TEST(FlippedBitInValueIsCaught) {
  const std::string dir = TempDir("bitflip");
  {
    auto store = OpenAt(dir);
    CHECK_OK(store->Put("first", "aaaaaaaa"));
    CHECK_OK(store->Put("second", "bbbbbbbb"));
    CHECK_OK(store->SyncNow());
  }
  const std::string segment = dir + "/0000000001.data";
  const int fd = ::open(segment.c_str(), O_RDWR);
  CHECK(fd >= 0);
  // Corrupt a byte inside the second record's value.
  char byte = 0;
  const off_t target = 20 + 5 + 8 + 20 + 6 + 2;
  CHECK(::pread(fd, &byte, 1, target) == 1);
  byte = static_cast<char>(byte ^ 0x40);
  CHECK(::pwrite(fd, &byte, 1, target) == 1);
  ::close(fd);

  auto reopened = OpenAt(dir);
  CHECK(reopened != nullptr);
  // The checksum fails, so recovery cuts the log at that record. The record
  // before it is untouched.
  CHECK(reopened->recovery().truncated);
  CHECK_EQ(reopened->Get("first").value_or(""), std::string("aaaaaaaa"));
  fs::remove_all(dir);
}

TEST(CompactionReclaimsDeadBytes) {
  const std::string dir = TempDir("compact");
  Options options;
  options.max_segment_bytes = 32 * 1024;
  auto store = OpenAt(dir, options);
  CHECK(store != nullptr);
  for (int round = 0; round < 40; ++round) {
    for (int i = 0; i < 100; ++i) {
      CHECK_OK(store->Put("key-" + std::to_string(i),
                          std::string(64, 'a' + (round % 26))));
    }
  }
  const auto before = store->GetStats();
  CHECK(before.dead_bytes > 0);
  CHECK_OK(store->Compact());
  const auto after = store->GetStats();
  CHECK(after.bytes_on_disk < before.bytes_on_disk);
  CHECK_EQ(after.live_keys, std::size_t{100});
  for (int i = 0; i < 100; ++i) {
    CHECK_EQ(store->Get("key-" + std::to_string(i)).value_or("").size(),
             std::size_t{64});
  }
  // And the compacted log must still replay correctly.
  store.reset();
  auto reopened = OpenAt(dir, options);
  CHECK(reopened != nullptr);
  CHECK_EQ(reopened->Keys().size(), std::size_t{100});
  CHECK_EQ(reopened->Get("key-42").value_or("").size(), std::size_t{64});
  fs::remove_all(dir);
}

TEST(CompactionDropsDeletedKeys) {
  const std::string dir = TempDir("compact-delete");
  Options options;
  options.max_segment_bytes = 16 * 1024;
  auto store = OpenAt(dir, options);
  for (int i = 0; i < 400; ++i) {
    CHECK_OK(store->Put("k" + std::to_string(i), std::string(100, 'x')));
  }
  for (int i = 0; i < 400; i += 2) {
    CHECK_OK(store->Delete("k" + std::to_string(i)));
  }
  CHECK_OK(store->Compact());
  CHECK_EQ(store->Keys().size(), std::size_t{200});
  store.reset();
  auto reopened = OpenAt(dir, options);
  CHECK_EQ(reopened->Keys().size(), std::size_t{200});
  CHECK(!reopened->Get("k0").has_value());
  CHECK(reopened->Get("k1").has_value());
  fs::remove_all(dir);
}

TEST(ConcurrentReadersSeeConsistentValues) {
  const std::string dir = TempDir("threads");
  Options options;
  options.max_segment_bytes = 256 * 1024;
  auto store = OpenAt(dir, options);
  CHECK(store != nullptr);
  const int keys = 200;
  for (int i = 0; i < keys; ++i) {
    CHECK_OK(store->Put("k" + std::to_string(i), std::string(128, 'v')));
  }

  std::atomic<bool> running{true};
  std::atomic<int> bad{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      std::mt19937 rng(std::random_device{}());
      while (running.load()) {
        const int i = static_cast<int>(rng() % keys);
        const auto value = store->Get("k" + std::to_string(i));
        // Every value ever written for these keys is 128 bytes long, so a
        // short read would mean a reader saw a partially written record.
        if (!value.has_value() || value->size() != 128) ++bad;
      }
    });
  }
  std::thread writer([&] {
    for (int round = 0; round < 60; ++round) {
      for (int i = 0; i < keys; ++i) {
        store->Put("k" + std::to_string(i),
                   std::string(128, 'a' + (round % 26)));
      }
    }
  });
  writer.join();
  running = false;
  for (auto& reader : readers) reader.join();
  CHECK_EQ(bad.load(), 0);
  fs::remove_all(dir);
}

TEST(CompactionIsSafeWhileReadersRun) {
  const std::string dir = TempDir("compact-threads");
  Options options;
  options.max_segment_bytes = 64 * 1024;
  auto store = OpenAt(dir, options);
  const int keys = 300;
  for (int round = 0; round < 6; ++round) {
    for (int i = 0; i < keys; ++i) {
      CHECK_OK(store->Put("k" + std::to_string(i), std::string(200, 'z')));
    }
  }
  std::atomic<bool> running{true};
  std::atomic<int> bad{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&, seed = t] {
      std::mt19937 rng(7 + seed);
      while (running.load()) {
        const auto value = store->Get("k" + std::to_string(rng() % keys));
        if (!value.has_value() || value->size() != 200) ++bad;
      }
    });
  }
  CHECK_OK(store->Compact());
  running = false;
  for (auto& reader : readers) reader.join();
  CHECK_EQ(bad.load(), 0);
  fs::remove_all(dir);
}

TEST(SegmentsRollOverAtTheConfiguredSize) {
  const std::string dir = TempDir("roll");
  Options options;
  options.max_segment_bytes = 8 * 1024;
  auto store = OpenAt(dir, options);
  for (int i = 0; i < 400; ++i) {
    CHECK_OK(store->Put("key" + std::to_string(i), std::string(64, 'q')));
  }
  CHECK(store->GetStats().segments > 1);
  for (const auto& entry : fs::directory_iterator(dir)) {
    CHECK(fs::file_size(entry.path()) <= 8 * 1024 + 1024);
  }
  fs::remove_all(dir);
}

TEST(GroupCommitKeepsEveryAcknowledgedWrite) {
  // Many writers, every one of them durable on return. Whatever batching
  // happens underneath, no write may be lost or garbled.
  const std::string dir = TempDir("group");
  Options options;
  options.sync = Sync::kAlways;
  options.group_commit = true;
  auto store = OpenAt(dir, options);
  CHECK(store != nullptr);

  const int threads = 6;
  const int each = 150;
  std::vector<std::thread> writers;
  for (int t = 0; t < threads; ++t) {
    writers.emplace_back([&, t] {
      for (int i = 0; i < each; ++i) {
        const std::string key = "t" + std::to_string(t) + "-" + std::to_string(i);
        store->Put(key, std::string(200, 'a' + t));
      }
    });
  }
  for (auto& writer : writers) writer.join();

  const auto stats = store->GetStats();
  CHECK_EQ(stats.live_keys, std::size_t{threads * each});
  // With six writers in flight, a flush that covered exactly one write every
  // time would mean the batching never happened.
  CHECK(stats.writes_per_flush > 1.0);

  store.reset();
  auto reopened = OpenAt(dir, options);
  CHECK(reopened != nullptr);
  CHECK_EQ(reopened->Keys().size(), std::size_t{threads * each});
  for (int t = 0; t < threads; ++t) {
    for (int i = 0; i < each; ++i) {
      const auto value =
          reopened->Get("t" + std::to_string(t) + "-" + std::to_string(i));
      CHECK(value.has_value());
      CHECK_EQ(value->size(), std::size_t{200});
      CHECK_EQ((*value)[0], static_cast<char>('a' + t));
    }
  }
  fs::remove_all(dir);
}

TEST(GroupCommitCanBeTurnedOff) {
  const std::string dir = TempDir("nogroup");
  Options options;
  options.sync = Sync::kAlways;
  options.group_commit = false;
  auto store = OpenAt(dir, options);
  for (int i = 0; i < 40; ++i) {
    CHECK_OK(store->Put("k" + std::to_string(i), "v"));
  }
  // One flush per write, by definition.
  const auto stats = store->GetStats();
  CHECK_EQ(stats.flushes, std::uint64_t{40});
  CHECK_EQ(store->Get("k39").value_or(""), std::string("v"));
  fs::remove_all(dir);
}

int main() {
  std::srand(static_cast<unsigned>(::getpid()));
  return harness::RunAll();
}
