// Crash safety under SIGKILL.
//
// A child process writes in a loop and reports each acknowledged write to the
// parent through a pipe. The parent kills it with SIGKILL at an unpredictable
// moment, reopens the store, and checks two things:
//
//   1. every write the child acknowledged is still readable and correct;
//   2. the store reopens cleanly and accepts new writes, even though the last
//      append was very likely cut in half.
//
// What this does and does not prove: SIGKILL destroys the process but leaves
// the kernel page cache intact, so this exercises torn records and partial
// appends, which is where log-structured stores actually break. It does not
// simulate power loss. For that the fsync policy matters, and testing it
// honestly needs a machine you can cut power to.

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "kvstore/kvstore.h"

namespace fs = std::filesystem;
using kvstore::Options;
using kvstore::Store;
using kvstore::Sync;

namespace {

constexpr int kValueSize = 4096;

std::string ValueFor(int index) {
  std::string value(kValueSize, static_cast<char>('A' + (index % 26)));
  const std::string stamp = std::to_string(index);
  std::memcpy(value.data(), stamp.data(), stamp.size());
  value[stamp.size()] = ':';
  return value;
}

[[noreturn]] void RunChild(const std::string& dir, int ack_fd, Sync policy) {
  Options options;
  options.sync = policy;
  options.max_segment_bytes = 1024 * 1024;
  std::unique_ptr<Store> store;
  if (!Store::Open(dir, options, &store).ok()) _exit(2);

  for (int i = 0;; ++i) {
    if (!store->Put("key-" + std::to_string(i), ValueFor(i)).ok()) _exit(3);
    // Only now is the write acknowledged: with Sync::kAlways the record has
    // been fsynced before this line runs.
    const std::string ack = std::to_string(i) + "\n";
    if (::write(ack_fd, ack.data(), ack.size()) < 0) _exit(4);
  }
}

struct Outcome {
  bool passed = false;
  int acknowledged = -1;
  bool truncated = false;
  std::uint64_t truncated_bytes = 0;
};

Outcome RunOnce(const std::string& dir, int kill_after_acks, Sync policy) {
  Outcome outcome;
  fs::remove_all(dir);

  int pipe_fds[2];
  if (::pipe(pipe_fds) != 0) return outcome;

  const pid_t pid = ::fork();
  if (pid == 0) {
    ::close(pipe_fds[0]);
    RunChild(dir, pipe_fds[1], policy);
  }
  ::close(pipe_fds[1]);

  // Count acknowledged writes until we have seen enough, then kill.
  std::string buffer;
  char chunk[4096];
  int last_ack = -1;
  while (last_ack + 1 < kill_after_acks) {
    const ssize_t n = ::read(pipe_fds[0], chunk, sizeof(chunk));
    if (n <= 0) break;
    buffer.append(chunk, static_cast<std::size_t>(n));
    std::size_t newline = buffer.rfind('\n');
    if (newline == std::string::npos) continue;
    std::size_t start = buffer.rfind('\n', newline - 1);
    start = (start == std::string::npos) ? 0 : start + 1;
    last_ack = std::atoi(buffer.substr(start, newline - start).c_str());
    buffer.clear();
  }
  ::kill(pid, SIGKILL);
  int wait_status = 0;
  ::waitpid(pid, &wait_status, 0);
  ::close(pipe_fds[0]);

  if (last_ack < 0) {
    std::printf("    child never acknowledged a write\n");
    return outcome;
  }
  outcome.acknowledged = last_ack;

  Options options;
  options.sync = policy;
  options.max_segment_bytes = 1024 * 1024;
  std::unique_ptr<Store> store;
  const auto status = Store::Open(dir, options, &store);
  if (!status.ok()) {
    std::printf("    reopen failed: %s\n", status.message().c_str());
    return outcome;
  }
  outcome.truncated = store->recovery().truncated;
  outcome.truncated_bytes = store->recovery().truncated_bytes;

  for (int i = 0; i <= last_ack; ++i) {
    const auto value = store->Get("key-" + std::to_string(i));
    if (!value.has_value()) {
      std::printf("    lost acknowledged write %d of %d\n", i, last_ack);
      return outcome;
    }
    if (*value != ValueFor(i)) {
      std::printf("    value for %d is corrupt (%zu bytes)\n", i,
                  value->size());
      return outcome;
    }
  }
  // The store has to be usable again, not merely readable.
  if (!store->Put("after-crash", "ok").ok()) {
    std::printf("    store is not writable after recovery\n");
    return outcome;
  }
  if (store->Get("after-crash").value_or("") != "ok") {
    std::printf("    write after recovery did not read back\n");
    return outcome;
  }
  outcome.passed = true;
  return outcome;
}

}  // namespace

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 20;
  const std::string dir =
      (fs::temp_directory_path() / "kvstore-crash").string();

  int failures = 0;
  int torn_tails = 0;
  std::uint64_t acknowledged = 0;

  for (int round = 0; round < rounds; ++round) {
    // Vary the kill point so it lands at different places in the append path.
    const int acks = 5 + (round * 37) % 400;
    const Sync policy = (round % 2 == 0) ? Sync::kAlways : Sync::kOs;
    const Outcome outcome = RunOnce(dir, acks, policy);
    if (!outcome.passed) {
      std::printf("  round %d FAILED (policy %s, killed after %d acks)\n",
                  round, policy == Sync::kAlways ? "always" : "os", acks);
      ++failures;
      continue;
    }
    if (outcome.truncated) ++torn_tails;
    acknowledged += static_cast<std::uint64_t>(outcome.acknowledged) + 1;
  }
  fs::remove_all(dir);

  std::printf(
      "%s: %d rounds, %llu acknowledged writes verified after SIGKILL, "
      "%d rounds left a torn record at the tail\n",
      failures == 0 ? "PASS" : "FAIL", rounds,
      static_cast<unsigned long long>(acknowledged), torn_tails);
  return failures == 0 ? 0 : 1;
}
