// What can go wrong while compaction is swapping files.
//
// The first test needs a crash at an exact point: after some of the old
// segments are gone and before the rest are. This binary supplies its own
// unlink(), which kills the process once a set number of calls have gone
// through, so every such point is tried rather than hoped for.
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

#include "harness.h"
#include "kvstore/kvstore.h"

namespace fs = std::filesystem;
using kvstore::Options;
using kvstore::Store;

static int unlinks_left = -1;  // -1: never die

extern "C" int unlink(const char* path) {
  if (unlinks_left == 0) ::_exit(9);
  if (unlinks_left > 0) --unlinks_left;
  return ::unlinkat(AT_FDCWD, path, 0);
}

namespace {

std::string TempDir(const std::string& label) {
  const fs::path path = fs::temp_directory_path() /
                        ("kvstore-" + label + "-" + std::to_string(::getpid()));
  fs::remove_all(path);
  return path.string();
}

std::unique_ptr<Store> OpenAt(const std::string& dir, Options options = {}) {
  std::unique_ptr<Store> store;
  if (const auto status = Store::Open(dir, options, &store); !status.ok()) {
    std::printf("    open failed: %s\n", status.message().c_str());
  }
  return store;
}

}  // namespace

TEST(DeletedKeyStaysDeletedWhereverCompactionDies) {
  int deaths = 0;
  for (int allowed = 0; allowed < 8; ++allowed) {
    const std::string dir = TempDir("ghost");
    std::fflush(stdout);
    const pid_t child = ::fork();
    if (child == 0) {
      auto store = OpenAt(dir);
      store->Put("ghost", "should not come back");
      store->Put("kept", "one");
      store->Compact();  // moves the value into a higher-numbered segment
      store->Delete("ghost");
      store->Put("kept", "two");
      unlinks_left = allowed;
      store->Compact();
      ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    if (WEXITSTATUS(status) == 9) ++deaths;

    // Twice: finishing the interrupted merge must itself be repeatable.
    for (int open = 0; open < 2; ++open) {
      auto store = OpenAt(dir);
      CHECK(store != nullptr);
      CHECK(!store->Get("ghost").has_value());
      CHECK_EQ(store->Get("kept").value_or(""), std::string("two"));
    }
    fs::remove_all(dir);
  }
  CHECK(deaths >= 2);  // otherwise this proved nothing
}

// Writers and the merge both create segments. They used to be able to pick the
// same number and write into the same file.
TEST(WritersRollingSegmentsDuringCompactionLoseNothing) {
  const std::string dir = TempDir("roll");
  Options options;
  options.max_segment_bytes = 16 * 1024;
  constexpr int kOld = 4000;
  constexpr int kNew = 20000;
  auto store = OpenAt(dir, options);
  for (int i = 0; i < kOld; ++i) {
    CHECK_OK(store->Put("old" + std::to_string(i), std::string(40, 'o')));
  }
  std::atomic<bool> done{false};
  std::thread writer([&] {
    for (int i = 0; i < kNew; ++i) {
      store->Put("new" + std::to_string(i), "v" + std::to_string(i));
    }
    done = true;
  });
  int rounds = 0;
  bool compacted = true;
  while (!done || rounds == 0) {
    compacted = compacted && store->Compact().ok();
    ++rounds;
  }
  writer.join();
  CHECK(compacted);

  const auto wrong = [&](Store& s) {
    int count = 0;
    for (int i = 0; i < kOld; ++i) {
      if (s.Get("old" + std::to_string(i)).value_or("") != std::string(40, 'o')) ++count;
    }
    for (int i = 0; i < kNew; ++i) {
      if (s.Get("new" + std::to_string(i)).value_or("") != "v" + std::to_string(i)) ++count;
    }
    return count;
  };
  const int live = wrong(*store);
  store.reset();
  store = OpenAt(dir, options);
  const int reopened = wrong(*store);
  if (live + reopened > 0) {
    std::printf("    %d of %d wrong, %d after reopening (%d compactions)\n", live,
                kOld + kNew, reopened, rounds);
  }
  CHECK_EQ(live, 0);
  CHECK_EQ(reopened, 0);
  fs::remove_all(dir);
}

// More segments than the process may have files open.
TEST(MoreSegmentsThanFileDescriptors) {
  const std::string dir = TempDir("fds");
  rlimit before{};
  ::getrlimit(RLIMIT_NOFILE, &before);
  rlimit low = before;
  low.rlim_cur = 128;
  ::setrlimit(RLIMIT_NOFILE, &low);

  Options options;
  options.max_segment_bytes = 1024;
  constexpr int kKeys = 6000;  // roughly 400 segments
  int unreadable = 0;
  int lost = 0;
  bool compacted = false;
  {
    auto store = OpenAt(dir, options);
    for (int i = 0; i < kKeys; ++i) store->Put("k" + std::to_string(i), std::string(40, 'v'));
    for (int i = 0; i < kKeys; ++i) {
      if (!store->Get("k" + std::to_string(i))) ++unreadable;
    }
    compacted = store->Compact().ok();
    for (int i = 0; i < kKeys; ++i) {
      if (!store->Get("k" + std::to_string(i))) ++lost;
    }
  }
  ::setrlimit(RLIMIT_NOFILE, &before);
  if (unreadable + lost > 0) {
    std::printf("    %d of %d unreadable, %d after compacting\n", unreadable, kKeys, lost);
  }
  CHECK_EQ(unreadable, 0);
  CHECK(compacted);
  CHECK_EQ(lost, 0);
  fs::remove_all(dir);
}

// If a live record cannot be read, compaction must stop, not skip it and then
// delete the file it was in.
TEST(CompactionRefusesToDropWhatItCannotRead) {
  const std::string dir = TempDir("unreadable");
  {
    auto store = OpenAt(dir);
    CHECK_OK(store->Put("a", "first"));
    CHECK_OK(store->Put("b", "second"));
    // The file shrinks under the store: "b" can no longer be read back.
    const fs::path file = fs::path(dir) / "0000000001.data";
    fs::resize_file(file, fs::file_size(file) - 3);
    CHECK(!store->Compact().ok());
    CHECK(fs::exists(file));
    CHECK_EQ(store->Get("a").value_or(""), std::string("first"));
    CHECK_OK(store->Put("c", "still works"));
  }
  auto store = OpenAt(dir);
  CHECK_EQ(store->Get("a").value_or(""), std::string("first"));
  CHECK_EQ(store->Get("c").value_or(""), std::string("still works"));
  fs::remove_all(dir);
}

int main() { return harness::RunAll(); }
