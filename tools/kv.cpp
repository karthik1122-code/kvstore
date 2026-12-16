// A small command line over the store, so the library can be exercised
// without writing code.
//
//   kv <dir> put <key> <value>
//   kv <dir> get <key>
//   kv <dir> del <key>
//   kv <dir> keys
//   kv <dir> stats
//   kv <dir> compact

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include "kvstore/kvstore.h"

namespace {

int Usage() {
  std::fprintf(stderr,
               "usage: kv <directory> <command> [arguments]\n"
               "  put <key> <value>   store a value\n"
               "  get <key>           print a value, exit 1 if absent\n"
               "  del <key>           remove a key\n"
               "  keys                list live keys\n"
               "  stats               show segment and space usage\n"
               "  compact             reclaim space from dead records\n"
               "\n"
               "  --sync=always|os|interval   durability (default: os)\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return Usage();

  kvstore::Options options;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg.rfind("--sync=", 0) == 0) {
      const std::string value = arg.substr(7);
      if (value == "always") options.sync = kvstore::Sync::kAlways;
      else if (value == "interval") options.sync = kvstore::Sync::kInterval;
      else if (value == "os") options.sync = kvstore::Sync::kOs;
      else return Usage();
    } else {
      args.push_back(arg);
    }
  }
  if (args.size() < 2) return Usage();

  const std::string& dir = args[0];
  const std::string& command = args[1];

  std::unique_ptr<kvstore::Store> store;
  if (const auto status = kvstore::Store::Open(dir, options, &store);
      !status.ok()) {
    std::fprintf(stderr, "open: %s\n", status.message().c_str());
    return 1;
  }
  if (store->recovery().truncated) {
    std::fprintf(stderr, "recovery: dropped %llu bytes of a torn tail record\n",
                 static_cast<unsigned long long>(
                     store->recovery().truncated_bytes));
  }

  if (command == "put" && args.size() == 4) {
    if (const auto status = store->Put(args[2], args[3]); !status.ok()) {
      std::fprintf(stderr, "put: %s\n", status.message().c_str());
      return 1;
    }
    return 0;
  }
  if (command == "get" && args.size() == 3) {
    const auto value = store->Get(args[2]);
    if (!value.has_value()) return 1;
    std::cout.write(value->data(), static_cast<std::streamsize>(value->size()));
    std::cout << '\n';
    return 0;
  }
  if (command == "del" && args.size() == 3) {
    bool existed = false;
    if (const auto status = store->Delete(args[2], &existed); !status.ok()) {
      std::fprintf(stderr, "delete: %s\n", status.message().c_str());
      return 1;
    }
    return existed ? 0 : 1;
  }
  if (command == "keys" && args.size() == 2) {
    for (const auto& key : store->Keys()) std::cout << key << '\n';
    return 0;
  }
  if (command == "stats" && args.size() == 2) {
    const auto stats = store->GetStats();
    std::printf("live keys     %llu\n", (unsigned long long)stats.live_keys);
    std::printf("segments      %llu\n", (unsigned long long)stats.segments);
    std::printf("bytes on disk %llu\n", (unsigned long long)stats.bytes_on_disk);
    std::printf("dead bytes    %llu\n", (unsigned long long)stats.dead_bytes);
    return 0;
  }
  if (command == "compact" && args.size() == 2) {
    const auto before = store->GetStats();
    if (const auto status = store->Compact(); !status.ok()) {
      std::fprintf(stderr, "compact: %s\n", status.message().c_str());
      return 1;
    }
    const auto after = store->GetStats();
    std::printf("reclaimed %lld bytes\n",
                (long long)before.bytes_on_disk - (long long)after.bytes_on_disk);
    return 0;
  }
  return Usage();
}
