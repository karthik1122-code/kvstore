# kvstore

[Kill it in your browser](https://karthikuppari.vercel.app/labs/kvstore/)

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

Merged segments leave tombstones out, so deleting the old files one by one is
not safe on its own. Lose power after the file holding a tombstone is gone and
before the file holding the value it cancelled, and the deleted key is back.
So the switch is a single step: once the merged files are flushed, a small file
named `merge.done` listing the old segments is renamed into place. If the
process dies before that, every old segment is still there. If it dies after,
the next open finishes deleting them before it reads anything.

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
./build/store_test     # 13 tests
./build/crash_test 20  # SIGKILL rounds
./build/compact_test   # 4 tests
```

`store_test` covers the basics, reopen-and-replay, a torn tail record, a
flipped bit inside a value, compaction with concurrent readers, segment
rollover, and group commit: six threads writing durably at once, every
acknowledged write readable after reopen, with proof that the flushes were
actually shared.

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

`compact_test` covers what compaction can get wrong. It kills the process after
each individual `unlink`, rolls segments from a writer while a merge is running,
opens more segments than the process may have files open, and makes a live
record unreadable halfway through. Each of the four failed on the first version
of this code:

- a deleted key could come back after a crash during clean-up
- a writer and a merge could pick the same segment number and write into the
  same file, which corrupted most of the records in the test
- the cache of open segments had no limit, so with enough segments reads
  started returning nothing
- a live record the merge could not read was skipped, and then the file holding
  the only copy was deleted

CI runs the suite on Linux for every change and on macOS weekly, and the unit tests again under the
address, thread and undefined-behaviour sanitizers. The suite is clean under
ThreadSanitizer; the one race it did find was in the test itself, a loop
counter captured by reference, which is a good argument for running the
sanitizer over the tests and not only the library.

## Benchmarks

`./build/bench 40000 256 150000` — 40,000 records, 256-byte values, 150,000
random reads, compared against SQLite at a matched durability setting.

Measured on a 2-core Linux container with a virtualised filesystem. Absolute
numbers will differ on real hardware; the shape of the comparison is the
point.

**Durable writes, fsync on every write**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `sync=always` | 9,895 | 73.9 us | 308.0 us | 4,162.6 us |
| sqlite `synchronous=FULL` | 13,985 | 52.2 us | 234.8 us | 4,102.2 us |

**Buffered writes, durability left to the OS**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `sync=os` | 652,113 | 1.1 us | 3.3 us | 15.9 us |
| sqlite `synchronous=OFF` | 175,408 | 4.5 us | 19.3 us | 123.0 us |

**Random point reads**

| | ops/s | p50 | p99 | p99.9 |
|---|---|---|---|---|
| kvstore `get` | 809,783 | 1.1 us | 1.9 us | 19.6 us |
| sqlite `select` | 311,216 | 3.0 us | 4.9 us | 50.9 us |

Single-threaded, SQLite is faster at durable writes. That is the honest
result and it is not surprising: one `fsync` per put is one device round trip
per put, while SQLite's WAL amortises it.

**Group commit**

The answer to that is to stop making every writer pay separately. When writers
overlap, the first one to find no flush running becomes the leader: it notes
how far the log has been appended, `fsync`s once outside the lock so the others
can keep appending meanwhile, then publishes that mark and wakes everyone whose
write it covered.

| Writers | Group commit | ops/s | p50 | writes per flush |
|---|---|---|---|---|
| 1 | off | 10,147 | 72.4 us | 1.0 |
| 1 | on | 8,086 | 81.3 us | 1.0 |
| 4 | off | 8,060 | 239.7 us | 1.0 |
| 4 | on | 10,500 | 213.2 us | 2.3 |
| 8 | off | 8,042 | 492.5 us | 1.0 |
| 8 | on | 15,778 | 277.2 us | 4.2 |

A single writer is slightly slower with it on, and that is the trade: there is
nobody to batch with, so the condition variable is pure overhead. With eight
writers one flush covers four writes and throughput nearly doubles, past
single-threaded SQLite. It is on by default and `Options::group_commit`
turns it off.

What it does not change is the guarantee. `Put` still returns only once the
record is on the device; it may simply have travelled there in company.

Where kvstore wins is the part its design is actually about: appends with no
B-tree to maintain, and reads that are one hash lookup and one `pread` with no
page cache of its own to walk.

## Limits

- The index lives in memory, so key count is bounded by RAM. Roughly 100 bytes
  per key here.
- One writer at a time. Concurrent writers serialise on the index lock for
  the append itself, though group commit means they no longer serialise on
  the flush.
- No range scans. A hash index has no ordering; that needs an LSM tree or a
  B-tree.

- `Get` returns nothing both for a missing key and for a failed read. It should
  tell them apart.
- Compaction is manual. There is no background thread deciding when to run it.

## The site

`site/` is one static page with the store running in it: `src/` compiled to
WebAssembly without changes (`web/build.sh`), writing to a disk kept in memory
(`site/disk.js`). Killing it there cuts a write off at a chosen byte and throws
the instance away, so the recovery you see is `Store::Open` doing its job on
what was left.

```
python3 -m http.server 8000 --directory site
node --test web/site.test.mjs     # 300 kills against the browser build
```

Page motion is [Motion](https://motion.dev) (MIT, bundled). The picture is
*Waterloo Bridge, Gray Weather* by Claude Monet (1900), a public-domain image
from the Art Institute of Chicago with its colours lifted. To put it online,
point any static host at `site/`; on Vercel, set the root directory to `site`.

## Layout

```
include/kvstore/   public header and the reader-writer lock
src/               record encoding, CRC-32C, the store itself
tests/             unit tests, crash tests, a small test harness
bench/             the benchmark harness
tools/             the kv command line
site/              the web page
web/               the browser build and its tests
```
