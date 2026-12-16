// Benchmark harness.
//
// The same workload runs against kvstore and against SQLite at a matched
// durability setting, because a store that does not fsync will always look
// faster than one that does and the comparison would mean nothing.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <thread>
#include <string>
#include <vector>

#include "kvstore/kvstore.h"

#ifdef KVSTORE_HAVE_SQLITE
#include <sqlite3.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

struct Summary {
  double seconds = 0;
  double ops_per_second = 0;
  double p50_us = 0;
  double p99_us = 0;
  double p999_us = 0;
};

Summary Summarize(std::vector<double>& samples_us, double seconds) {
  Summary summary;
  summary.seconds = seconds;
  if (samples_us.empty()) return summary;
  std::sort(samples_us.begin(), samples_us.end());
  const auto at = [&](double q) {
    const std::size_t index = static_cast<std::size_t>(
        q * static_cast<double>(samples_us.size() - 1));
    return samples_us[index];
  };
  summary.ops_per_second = static_cast<double>(samples_us.size()) / seconds;
  summary.p50_us = at(0.50);
  summary.p99_us = at(0.99);
  summary.p999_us = at(0.999);
  return summary;
}

void Report(const char* label, const Summary& summary) {
  std::printf("  %-26s %10.0f ops/s   p50 %8.1f us   p99 %9.1f us   p99.9 %9.1f us\n",
              label, summary.ops_per_second, summary.p50_us, summary.p99_us,
              summary.p999_us);
}

std::vector<std::string> MakeKeys(int count) {
  std::vector<std::string> keys;
  keys.reserve(count);
  for (int i = 0; i < count; ++i) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "key:%012d", i);
    keys.emplace_back(buffer);
  }
  return keys;
}

Summary BenchKvWrites(const std::string& dir, const std::vector<std::string>& keys,
                      const std::string& value, kvstore::Sync policy) {
  fs::remove_all(dir);
  kvstore::Options options;
  options.sync = policy;
  std::unique_ptr<kvstore::Store> store;
  if (!kvstore::Store::Open(dir, options, &store).ok()) return {};

  std::vector<double> samples;
  samples.reserve(keys.size());
  const auto started = Clock::now();
  for (const auto& key : keys) {
    const auto before = Clock::now();
    store->Put(key, value);
    samples.push_back(std::chrono::duration<double, std::micro>(
                          Clock::now() - before)
                          .count());
  }
  const double seconds =
      std::chrono::duration<double>(Clock::now() - started).count();
  return Summarize(samples, seconds);
}

Summary BenchKvReads(const std::string& dir, const std::vector<std::string>& keys,
                     int reads) {
  kvstore::Options options;
  std::unique_ptr<kvstore::Store> store;
  if (!kvstore::Store::Open(dir, options, &store).ok()) return {};

  std::mt19937 rng(42);
  std::vector<double> samples;
  samples.reserve(reads);
  const auto started = Clock::now();
  for (int i = 0; i < reads; ++i) {
    const auto& key = keys[rng() % keys.size()];
    const auto before = Clock::now();
    volatile auto value = store->Get(key);
    (void)value;
    samples.push_back(std::chrono::duration<double, std::micro>(
                          Clock::now() - before)
                          .count());
  }
  const double seconds =
      std::chrono::duration<double>(Clock::now() - started).count();
  return Summarize(samples, seconds);
}

#ifdef KVSTORE_HAVE_SQLITE
struct Sqlite {
  sqlite3* db = nullptr;
  ~Sqlite() {
    if (db != nullptr) sqlite3_close(db);
  }
};

void Exec(sqlite3* db, const char* sql) { sqlite3_exec(db, sql, nullptr, nullptr, nullptr); }

Summary BenchSqliteWrites(const std::string& path,
                          const std::vector<std::string>& keys,
                          const std::string& value, bool durable) {
  fs::remove(path);
  fs::remove(path + "-wal");
  fs::remove(path + "-shm");
  Sqlite handle;
  if (sqlite3_open(path.c_str(), &handle.db) != SQLITE_OK) return {};
  Exec(handle.db, "PRAGMA journal_mode=WAL");
  Exec(handle.db, durable ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=OFF");
  Exec(handle.db, "CREATE TABLE IF NOT EXISTS kv (k TEXT PRIMARY KEY, v BLOB)");

  sqlite3_stmt* statement = nullptr;
  sqlite3_prepare_v2(handle.db, "INSERT OR REPLACE INTO kv VALUES (?, ?)", -1,
                     &statement, nullptr);
  std::vector<double> samples;
  samples.reserve(keys.size());
  const auto started = Clock::now();
  for (const auto& key : keys) {
    const auto before = Clock::now();
    sqlite3_bind_text(statement, 1, key.data(), static_cast<int>(key.size()),
                      SQLITE_STATIC);
    sqlite3_bind_blob(statement, 2, value.data(),
                      static_cast<int>(value.size()), SQLITE_STATIC);
    sqlite3_step(statement);
    sqlite3_reset(statement);
    samples.push_back(std::chrono::duration<double, std::micro>(
                          Clock::now() - before)
                          .count());
  }
  const double seconds =
      std::chrono::duration<double>(Clock::now() - started).count();
  sqlite3_finalize(statement);
  return Summarize(samples, seconds);
}

Summary BenchSqliteReads(const std::string& path,
                         const std::vector<std::string>& keys, int reads) {
  Sqlite handle;
  if (sqlite3_open(path.c_str(), &handle.db) != SQLITE_OK) return {};
  sqlite3_stmt* statement = nullptr;
  sqlite3_prepare_v2(handle.db, "SELECT v FROM kv WHERE k = ?", -1, &statement,
                     nullptr);
  std::mt19937 rng(42);
  std::vector<double> samples;
  samples.reserve(reads);
  const auto started = Clock::now();
  for (int i = 0; i < reads; ++i) {
    const auto& key = keys[rng() % keys.size()];
    const auto before = Clock::now();
    sqlite3_bind_text(statement, 1, key.data(), static_cast<int>(key.size()),
                      SQLITE_STATIC);
    if (sqlite3_step(statement) == SQLITE_ROW) {
      volatile int bytes = sqlite3_column_bytes(statement, 0);
      (void)bytes;
    }
    sqlite3_reset(statement);
    samples.push_back(std::chrono::duration<double, std::micro>(
                          Clock::now() - before)
                          .count());
  }
  const double seconds =
      std::chrono::duration<double>(Clock::now() - started).count();
  sqlite3_finalize(statement);
  return Summarize(samples, seconds);
}
#endif

// Durable writes from several threads at once.
//
// Group commit only has anything to do when writers overlap: one thread
// flushing alone still pays for one device round trip. This is the shape of
// load it exists for.
Summary BenchKvConcurrent(const std::string& dir,
                          const std::vector<std::string>& keys,
                          const std::string& value, int threads,
                          bool group_commit, double* writes_per_flush) {
  fs::remove_all(dir);
  kvstore::Options options;
  options.sync = kvstore::Sync::kAlways;
  options.group_commit = group_commit;
  std::unique_ptr<kvstore::Store> store;
  if (!kvstore::Store::Open(dir, options, &store).ok()) return {};

  std::vector<std::vector<double>> samples(threads);
  const std::size_t share = keys.size() / threads;
  const auto started = Clock::now();
  std::vector<std::thread> workers;
  for (int t = 0; t < threads; ++t) {
    workers.emplace_back([&, t] {
      samples[t].reserve(share);
      for (std::size_t i = t * share; i < (t + 1) * share; ++i) {
        const auto before = Clock::now();
        store->Put(keys[i], value);
        samples[t].push_back(
            std::chrono::duration<double, std::micro>(Clock::now() - before)
                .count());
      }
    });
  }
  for (auto& worker : workers) worker.join();
  const double seconds =
      std::chrono::duration<double>(Clock::now() - started).count();

  std::vector<double> all;
  for (auto& part : samples) all.insert(all.end(), part.begin(), part.end());
  if (writes_per_flush != nullptr) {
    *writes_per_flush = store->GetStats().writes_per_flush;
  }
  return Summarize(all, seconds);
}

}  // namespace

int main(int argc, char** argv) {
  const int records = argc > 1 ? std::atoi(argv[1]) : 50000;
  const int value_size = argc > 2 ? std::atoi(argv[2]) : 256;
  const int reads = argc > 3 ? std::atoi(argv[3]) : 200000;

  const auto keys = MakeKeys(records);
  const std::string value(value_size, 'v');
  const std::string dir = (fs::temp_directory_path() / "kvstore-bench").string();
  const std::string sqlite_path =
      (fs::temp_directory_path() / "kvstore-bench.sqlite").string();

  std::printf("records=%d value=%dB reads=%d\n\n", records, value_size, reads);

  std::printf("Durable writes (fsync on every write)\n");
  Report("kvstore sync=always", BenchKvWrites(dir, keys, value, kvstore::Sync::kAlways));
#ifdef KVSTORE_HAVE_SQLITE
  Report("sqlite synchronous=FULL", BenchSqliteWrites(sqlite_path, keys, value, true));
#endif

  std::printf("\nBuffered writes (durability left to the OS)\n");
  Report("kvstore sync=os", BenchKvWrites(dir, keys, value, kvstore::Sync::kOs));
#ifdef KVSTORE_HAVE_SQLITE
  Report("sqlite synchronous=OFF", BenchSqliteWrites(sqlite_path, keys, value, false));
#endif

  std::printf("\nDurable writes from several threads (fsync on every write)\n");
  for (const int threads : {1, 4, 8}) {
    for (const bool group : {false, true}) {
      double batch = 0;
      char label[64];
      std::snprintf(label, sizeof(label), "%d thread%s group=%s", threads,
                    threads == 1 ? " " : "s", group ? "on " : "off");
      const Summary summary =
          BenchKvConcurrent(dir, keys, value, threads, group, &batch);
      std::printf("  %-26s %10.0f ops/s   p50 %8.1f us   p99 %9.1f us   "
                  "%5.1f writes/flush\n",
                  label, summary.ops_per_second, summary.p50_us,
                  summary.p99_us, batch);
    }
  }

  std::printf("\nRandom point reads from a warm store\n");
  Report("kvstore get", BenchKvReads(dir, keys, reads));
#ifdef KVSTORE_HAVE_SQLITE
  Report("sqlite select", BenchSqliteReads(sqlite_path, keys, reads));
#endif

  fs::remove_all(dir);
  fs::remove(sqlite_path);
  fs::remove(sqlite_path + "-wal");
  fs::remove(sqlite_path + "-shm");
  return 0;
}
