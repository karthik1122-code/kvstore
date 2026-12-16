# kvstore

A crash-safe, log-structured key-value store in C++17. Writes append to a log
and are indexed in memory, so a put is one sequential write and a get is one
disk read. The log on disk is the only source of truth: the index is rebuilt
from it every time the store opens.

```cpp
#include "kvstore/kvstore.h"

kvstore::Options options;
options.sync = kvstore::Sync::kAlways;      // fsync before a put returns

std::unique_ptr<kvstore::Store> store;
kvstore::Store::Open("/var/lib/mydata", options, &store);

store->Put("user:42", payload);
if (auto value = store->Get("user:42")) use(*value);
store->Delete("user:42");
store->Compact();                            // reclaim overwritten records
```

Or from the shell:

```
kv /var/lib/mydata put user:42 hello
kv /var/lib/mydata get user:42
kv /var/lib/mydata stats
kv /var/lib/mydata compact
```

## Record format

```
 0        4            12        16        20
 +--------+------------+---------+---------+---------+-----------+
 | crc32c | sequence   | key_len | val_len |   key   |   value   |
 +--------+------------+---------+---------+---------+-----------+
```

The checksum covers every byte after itself, so a record that was half written
when the process died fails its check and is discarded. A delete is a record
whose `val_len` is `0xFFFFFFFF`.

`sequence` is a monotonic version stamp, not a clock. Recovery resolves
duplicate keys by comparing sequence numbers rather than trusting file order,
because compaction copies old records into new files. A wall-clock timestamp
would be wrong here twice over: two writes can land in the same millisecond,
and the clock can go backwards.

## Durability

`Sync` is a deliberate choice, not a tuning knob, and the three options are
not interchangeable:

| Setting | Survives a process crash | Survives power loss | Cost |
|---|---|---|---|
| `kOs` | yes | no, recent writes can vanish | none |
| `kAlways` | yes | yes | a device round trip per write |
| `kInterval` | yes | loses at most one interval | amortised |

A process crash is survivable without fsync because the kernel still holds the
page cache; power loss is not. Anything claiming to be both fast and
power-safe is doing one of them badly.

## Recovery

On open, every segment is replayed in order. A record is accepted only if its
lengths are sane and its checksum matches. The first record that fails either
check ends the scan, and the file is truncated there, because a crash during
an append leaves exactly one partial record at the tail. That is expected, not
an error, and `RecoveryReport::truncated_bytes` reports how much was dropped.

Guarding the lengths before trusting them matters: a corrupt header could
otherwise ask recovery to allocate several gigabytes for a key.

## Compaction

Compaction seals the active segment, then copies live records into fresh
segments while readers and writers carry on. Each copy keeps its original
sequence number, so a write that lands mid-merge still wins. When the merge
finishes, only keys whose sequence is unchanged are repointed, and the old
segments are unlinked.

Retiring a segment while a read is in flight is handled by reference counting:
readers hold a `shared_ptr` to the open file for the duration of the read, so
the descriptor closes when the last reader lets go, not when compaction says
so. Unlinking an open file is safe on POSIX; closing one out from under a
reader is not.

## Concurrency

One writer, many readers. The index sits behind a reader-writer lock, but a
read holds it only long enough to copy an index entry and take a reference to
the segment. The `pread` happens after the lock is released, so a slow disk
read never blocks a write.

The first version held the lock across the read and used `std::shared_mutex`.
Both were wrong. On glibc, `std::shared_mutex` prefers readers, so four reader
threads spinning on two cores starved the writer completely and the test suite
hung instead of finishing. The lock now asks for writer preference where the
platform offers it, and the critical section no longer contains any I/O.

## Tests

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/store_test     # 11 tests
./build/crash_test 20  # SIGKILL rounds
```

`store_test` covers the basics, reopen-and-replay, a torn tail record, a
flipped bit inside a value, compaction with concurrent readers, and segment
rollover.

`crash_test` is the one that matters. A child process writes in a loop and
reports each acknowledged write through a pipe. The parent kills it with
`SIGKILL` at an unpredictable point, reopens the store, and checks that every
acknowledged write is readable and correct, and that the store still accepts
new writes afterwards.

```
PASS: 20 rounds, 3530 acknowledged writes verified after SIGKILL,
      4 rounds left a torn record at the tail
```

What this proves and what it does not: `SIGKILL` destroys the process but
leaves the kernel page cache intact, so it exercises torn records and partial
appends, which is where log-structured stores actually break. It is not a
power-loss test. Testing that honestly needs hardware you can cut power to,
and no amount of `fsync` in a unit test substitutes for it.

CI runs the suite on Linux and macOS, and the unit tests again under the
address, thread and undefined-behaviour sanitizers. The suite is clean under
ThreadSanitizer; the one race it did find was in the test itself, a loop
counter captured by reference, which is a good argument for running the
sanitizer over the tests and not only the library.

## Benchmarks

`./build/bench 50000 256 200000` — 50,000 records, 256-byte values, 200,000
random reads, compared against SQLite at a matched durability setting.

Measured on a 2-core Linux container with a virtualised filesystem. Absolute
numbers will differ on real hardware; the shape of the comparison is the
point.

**Durable writes, fsync on every write**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `sync=always` | 13,640 | 66.2 us | 150.1 us | 395.3 us |
| sqlite `synchronous=FULL` | 19,028 | 50.8 us | 100.4 us | 488.8 us |

**Buffered writes, durability left to the OS**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `sync=os` | 691,249 | 1.1 us | 3.1 us | 17.2 us |
| sqlite `synchronous=OFF` | 181,728 | 4.4 us | 16.6 us | 111.3 us |

**Random point reads**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `get` | 1,105,123 | 0.8 us | 1.5 us | 17.7 us |
| sqlite `select` | 351,461 | 2.6 us | 4.4 us | 48.3 us |

SQLite is faster at durable writes, by about 40%. That is the honest result
and it is not surprising: kvstore pays one `fsync` per put, while SQLite's WAL
lets the engine amortise the device round trip. Matching it would mean group
commit, batching concurrent writers into a single flush. That is the obvious
next piece of work and it is not implemented here.

Where kvstore wins is the part its design is actually about: appends with no
B-tree to maintain, and reads that are one hash lookup and one `pread` with no
page cache of its own to walk.

## Limits

- The index lives in memory, so key count is bounded by RAM. Roughly 100 bytes
  per key here.
- One writer. Concurrent writers serialise on the index lock.
- No range scans. A hash index has no ordering; that needs an LSM tree or a
  B-tree.
- No group commit, as above.
- Compaction is manual. There is no background thread deciding when to run it.

## Layout

```
include/kvstore/   public header and the reader-writer lock
src/               record encoding, CRC-32C, the store itself
tests/             unit tests, crash tests, a small test harness
bench/             the benchmark harness
tools/             the kv command line
```
