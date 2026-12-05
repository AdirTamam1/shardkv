# shardkv

A multithreaded in-memory key-value store in C++17 on Linux, with a binary TCP
protocol, a hand-written block allocator, and its own test and benchmark
infrastructure. Clean under ThreadSanitizer and AddressSanitizer.

Every optimisation keeps its baseline in the tree behind a runtime flag:
`Store(1, ...)` is a single global mutex, `Store(n, false)` is `new`/`delete`.
Both are measured in the same run, so none of the numbers below rest on a
remembered "before".

## Measurements

Measured on 8 hardware threads, GCC 11.4 at `-O2`, Ubuntu 22.04 under WSL2.
Workload: 1.6M puts split across threads, each key read back once, 64-byte
values. Five runs per configuration, median reported, min and max shown
because the spread is what tells you whether a difference is real.

### Sharded locking vs a single mutex

| config | ops/sec (median) | min | max | seconds |
| --- | ---: | ---: | ---: | ---: |
| 1 shard (one mutex) | 355,802 | 332,871 | 362,054 | 8.994 |
| 512 shards | 5,873,931 | 3,944,541 | 6,154,473 | 0.545 |

**16.5x.** One mutex serializes eight threads: one works, seven queue. Splitting
the map into independently locked shards means two operations on keys that hash
to different shards never meet.

### Thread scaling, fixed total work

| threads | ops/sec | seconds | speedup |
| --- | ---: | ---: | ---: |
| 1 | 1,192,578 | 2.683 | 1.0x |
| 2 | 1,930,096 | 1.658 | 1.6x |
| 4 | 3,531,500 | 0.906 | 3.0x |
| 8 | 5,174,871 | 0.618 | 4.3x |

**4.3x on 8 hardware threads.** The returns fall off between 4 and 8 — 1→2 buys
38% of the time back, 4→8 only 32%. An earlier version of this benchmark gave
each thread its own fixed workload rather than splitting a fixed total, which
measures saturation instead of scaling and reported 2.1x. The number changed
because the benchmark was wrong, not the code.

### Shard count

| shards | ops/sec | seconds |
| --- | ---: | ---: |
| 1 | 347,299 | 9.214 |
| 8 | 1,144,073 | 2.797 |
| 64 | 2,692,958 | 1.188 |
| 256 | 4,749,426 | 0.674 |
| **512** | **5,610,392** | **0.570** |
| 1024 | 4,024,036 | 0.795 |
| 2048 | 3,714,728 | 0.861 |

Throughput climbs to 512 shards and falls after it. The initial choice was 16,
on the usual "two to four times the thread count" rule of thumb; measuring
showed that rule is wrong here by more than an order of magnitude. Past 512 the
locks and maps stop fitting in cache, and the run-to-run spread widens sharply
(1024 shards ranged from 3.85M to 5.51M across five runs), which is itself a
sign the configuration is past its useful point.

### Pool allocator vs new/delete

| config | ops/sec | min | max | values pooled |
| --- | ---: | ---: | ---: | ---: |
| new/delete | 6,036,964 | 4,842,184 | 6,184,593 | 0 |
| pool, 4k blocks/shard | 5,129,810 | 3,854,827 | 5,337,794 | 1,600,000 |
| pool, 1k blocks/shard | 5,289,295 | 4,431,391 | 5,516,376 | 512,000 |

**No improvement, and a small regression.** The pool is slightly slower, and the
ranges overlap enough that the 13% gap is near the edge of what this spread can
support.

The `values pooled` column is why this result can be trusted: 1,600,000 means
every single value took the pool path, so the comparison is not measuring an
allocator that quietly fell back to `std::string`. An earlier run with 4,096
blocks per shard pooled only 262,144 values — the pool filled up and the rest
fell through — and that number would have been meaningless.

Why it does not help: glibc's `malloc` keeps a per-thread cache, so repeatedly
allocating and freeing same-sized blocks from one thread is already close to a
free-list pop. The pool gives up generality to win a race that was already won.
What it buys instead is predictability — no fragmentation, no syscall, bounded
worst case — which matters in an embedded or real-time context, not here.

### Over the socket

| | |
| --- | --- |
| throughput | 9,030 ops/sec |
| p50 | 827 µs |
| p99 | 1,990 µs |
| p99.9 | 2,868 µs |

**This measures the client, not the server.** The Python load generator is
synchronous — send a request, wait for the reply, send the next — so throughput
is bounded by round-trip latency. 827 µs across 8 connections works out to
~9,700 ops/sec, which is what was measured. Python's GIL serializes the
per-request work on top of that.

Reporting this as server throughput would be false. Measuring the server
properly needs a compiled load generator, or pipelining many requests per
connection. See *Not finished* below.

## Architecture

```mermaid
flowchart TD
    Client -->|length-prefixed binary protocol over TCP| Server
    Server --> Protocol[Protocol: bytes to messages]
    Protocol --> Store[Store: routes by hash of key]
    Store --> S1[Shard 1]
    Store --> SN[Shard N]
    S1 --> P1[Pool 1]
    SN --> PN[Pool N]
```

Dependencies point one way and nothing reaches back up. `Protocol` never touches
a socket, which is what makes truncated and malformed frames testable without a
network. `Shard` does not know it is a shard — routing belongs to `Store`.

| component | owns | does not own |
| --- | --- | --- |
| `Pool` | fixed-size block allocation, free list | growth policy, returning memory to the OS |
| `Shard` | one map, one mutex | which keys belong to it |
| `Store` | n shards, routing by hash, the public API | networking, serialization |
| `Protocol` | the wire format, encode and decode | sockets, I/O |
| `Server` | the accept loop, thread pool, sockets | storage semantics |

## Design decisions

Full list with alternatives and costs in [decisions.md](decisions.md). Three
that come up most:

**`get` returns `std::optional<std::string>` by value.** A reference or pointer
into the map would outlive the lock protecting it: another thread erases the
key and the caller reads freed memory. The copy is made under the lock, so what
the caller gets belongs to the caller. `optional` also distinguishes a missing
key from a key whose value is empty, which a bare `std::string` cannot. The cost
is one copy per successful read.

**Shard count is a runtime parameter, not a compile-time constant.** This is
what let the benchmark sweep 1 through 2048 in one run and find that the chosen
default was wrong. The cost is `std::vector<std::unique_ptr<Shard>>` instead of
`std::array`, so shards are heap-allocated and reached through an indirection,
and `% n` with a runtime `n` cannot become a bit mask.

**The accept loop is woken by closing its own socket.** `accept()` blocks, so a
shutdown flag alone is never read and `stop()` hangs forever. Closing the
listening descriptor makes `accept()` fail and the loop exit. The cost is that
the loop cannot distinguish shutdown from a genuine accept error.

## Correctness

50 tests across five binaries, run in four configurations on every push: debug,
release, ThreadSanitizer, AddressSanitizer with UBSan.

Tests cover empty, single-element, boundary and malformed input per component.
The protocol tests take a valid frame and truncate it at every byte offset,
asserting each prefix is reported as incomplete rather than as a message or as
garbage — which is what actually happens on a real network and never on
localhost.

Found defects are recorded in [bugs.md](bugs.md). The one that matters: TSan
reported a data race on `listen_fd_` between `stop()` and the accept loop. All
50 tests passed without the sanitizer, in hundreds of runs, and the race never
produced a wrong result. It was a plain `int` written by one thread and read by
another.

## Build and run

Requires CMake 3.20+, a C++17 compiler, and Linux. GoogleTest is fetched during
configure.

```sh
cmake --preset release
cmake --build --preset release
ctest --test-dir build/release --output-on-failure
```

Sanitizers:

```sh
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
```

Benchmarks:

```sh
./build/release/bench/bench_store

./build/release/bench/kvserver --port 7777 --shards 512 --threads 8
python3 bench/bench_client.py --port 7777 --connections 8 --ops 20000
```

## Not finished

- **The socket benchmark measures the client.** A compiled load generator, or
  pipelining, would be needed to find the server's actual ceiling.
- **Blocking IO with a thread pool, not epoll.** Throughput over the network
  saturates on syscalls and context switches long before the shards do.
- **`size()` is approximate.** Summed across shards without a global lock, so
  the number was never true at any single instant.
- **`Pool::deallocate` validates nothing.** A double free or a foreign pointer
  corrupts the free list silently; ASan catches it, the allocator does not.
- **No persistence, clustering, replication or eviction.** Deliberately out of
  scope — these are different projects, not harder versions of this one.

A C++ client over the same sockets completes 320,000 requests in 2.19s under
ThreadSanitizer — roughly 146,000 ops/sec, before accounting for the 5-15x
slowdown the sanitizer imposes. That is more than an order of magnitude above
what the Python client reports, which settles the question: the 9,030 figure
measures the load generator, not the server.