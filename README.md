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

The benchmark warms up before timing, starts all threads from a spin barrier
so thread creation falls outside the measured window, and consumes every value
read so the optimiser cannot delete the lookups.

### Sharded locking vs a single mutex

| config | ops/sec (median) | min | max | seconds |
| --- | ---: | ---: | ---: | ---: |
| 1 shard (one mutex) | 355,802 | 332,871 | 362,054 | 8.994 |
| **512 shards** | **5,873,931** | 3,944,541 | 6,154,473 | **0.545** |

**16.5x**, from the same binary with one constructor argument changed. One
mutex serializes eight threads: one works, seven queue. Splitting the map into
independently locked shards means two operations on keys that hash to
different shards never meet.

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
showed that rule wrong here by more than an order of magnitude. Past the peak
the locks and maps stop fitting in cache, and the run-to-run spread widens
sharply — 1024 shards ranged from 3.85M to 5.51M across five runs, which is
itself a sign the configuration is past its useful point. Finding this is the
reason shard count is a runtime parameter rather than a compile-time constant.

### Thread scaling, fixed total work

| threads | ops/sec | seconds | speedup |
| --- | ---: | ---: | ---: |
| 1 | 1,192,578 | 2.683 | 1.0x |
| 2 | 1,930,096 | 1.658 | 1.6x |
| 4 | 3,531,500 | 0.906 | 3.0x |
| 8 | 5,174,871 | 0.618 | **4.3x** |

**4.3x on 8 hardware threads**, with returns falling off between 4 and 8.

This number was wrong twice before it was right. The first version gave each
thread its own fixed workload instead of splitting a fixed total — which
measures saturation, not scaling — and reported 2.1x, with eight threads
apparently slower than one. The second ran the sweep at 64 shards, where
threads were still choking on lock contention rather than on cores. Both times
the benchmark was wrong, not the code, and both times the only clue was a
number that did not make sense.

### Pool allocator vs new/delete

| config | ops/sec | min | max | values pooled |
| --- | ---: | ---: | ---: | ---: |
| new/delete | 6,036,964 | 4,842,184 | 6,184,593 | 0 |
| pool, 4k blocks/shard | 5,129,810 | 3,854,827 | 5,337,794 | 1,600,000 |
| pool, 1k blocks/shard | 5,289,295 | 4,431,391 | 5,516,376 | 512,000 |

**No improvement.** The hand-written allocator is marginally slower, and the
ranges overlap enough that the gap sits near the edge of what this spread can
support.

The `values pooled` column is why this result can be trusted: 1,600,000 means
every single value took the pool path, so the comparison is not measuring an
allocator that quietly filled up and fell back to `std::string`. An earlier run
with 4,096 blocks per shard pooled only 262,144 values and would have been
meaningless. Checking that the thing under test actually ran is the difference
between a measurement and a number.

Why it does not help: glibc's `malloc` keeps a per-thread cache, so repeatedly
allocating and freeing same-sized blocks from one thread is already close to a
free-list pop. The pool gives up generality to win a race that was already won.
What it buys instead is predictability — no fragmentation, no syscall, a
bounded worst case — which matters in an embedded or real-time context, and not
here. The honest conclusion is that this allocator is the right tool for a
different problem.

### Over the socket

| client | throughput | p50 | p99 | p99.9 |
| --- | ---: | ---: | ---: | ---: |
| Python, synchronous | 9,030 ops/sec | 827 µs | 1,990 µs | 2,868 µs |
| C++, under ThreadSanitizer | ~146,000 ops/sec | — | — | — |

**The Python figure measures the client, not the server.** The load generator is
synchronous — send a request, wait for the reply, send the next — so throughput
is bounded by round-trip latency. 827 µs across 8 connections works out to
~9,700 ops/sec, which is what was measured; Python's GIL serializes the
per-request work on top of that.

The C++ stress client over the same sockets completes 320,000 requests in 2.19s
*while running under ThreadSanitizer*, before accounting for the 5–15x slowdown
the sanitizer imposes — more than an order of magnitude above what the Python
client reports. That settles the question. Reporting the 9,030 figure as server
throughput would have been false, and the in-process number and the
over-the-socket number measure different things and are never mixed.

Measuring the server properly needs a compiled load generator, or pipelining
many requests per connection. See *Known limitations* below.

## Architecture

```mermaid
flowchart TD
    Client -->|length-prefixed binary frames over TCP| Server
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
| `Pool` | fixed-size block allocation; a free list threaded through the free blocks themselves | growth policy, returning memory to the OS |
| `Shard` | one map, one mutex | which keys belong to it |
| `Store` | n shards, routing by hash, the public API | networking, serialization |
| `Protocol` | the wire format, encode and decode | sockets, I/O |
| `Server` | the accept loop, thread pool, sockets | storage semantics |

The *does not own* column does most of the work. It is what stops a component
growing into everything, and it is the first thing checked when a new field is
added.

### The wire format

```
request    [ length: 4 ][ opcode: 1 ][ key_len: 2 ][ key ][ value ]
response   [ length: 4 ][ status: 1 ][ value ]

opcode     1 = Put   2 = Get   3 = Delete
status     0 = Ok    1 = NotFound   2 = Error
integers   big-endian, written by hand so byte order does not depend on the host
```

A 100-byte send may arrive as 40 bytes and then 60, or bundled together with the
next request. The four-byte length prefix is what restores the boundaries: read
until four bytes are present, decode the length, read until that many more have
arrived. Only then is there a message.

The decoder reports one of three outcomes — `Ok`, `Incomplete`, or `Malformed` —
and the distinction matters. `Incomplete` means read more; `Malformed` means the
stream is unrecoverable and the connection must close. A server that confuses
the two either hangs or drops healthy clients. Checks run before anything is
allocated: the length field is attacker-controlled, and believing it is how a
four-byte message becomes a four-gigabyte allocation.

### The free list

One large slab is requested from the OS at construction and carved into equal
blocks. Allocation takes the head of a free list; deallocation pushes a block
back onto it — a handful of instructions each, no searching, and no
fragmentation ever, because every block is interchangeable.

The list costs no memory of its own: a *free* block holds nothing, so the
address of the next free block is written into its first eight bytes. When the
block is handed out, the caller's data overwrites that link, which is safe
because an allocated block is no longer in the list.

The link is read and written with `memcpy` rather than a pointer cast. The cast
is shorter and works in practice, but it violates strict aliasing and a compiler
is entitled to assume it never happens; `memcpy` expresses the same thing
legally and optimises to the same instruction.

## Design decisions

Full list with alternatives and costs in [decisions.md](decisions.md). Four
that come up most:

**`get` returns `std::optional<std::string>` by value.** A reference or pointer
into the map would outlive the lock protecting it: another thread erases the key
and the caller reads freed memory — and it would pass every single-threaded test
before failing under load. The copy is made under the lock, so what the caller
gets belongs to the caller. `optional` also distinguishes a missing key from a
key whose value is empty, which a bare `std::string` cannot. **Cost:** one copy
per successful read; a callback invoked under the lock would recover it.

**Shard count is a runtime parameter, not a compile-time constant.** This is
what let the benchmark sweep 1 through 2048 in one run and find that the chosen
default was wrong. **Cost:** `std::vector<std::unique_ptr<Shard>>` instead of
`std::array`, so shards are heap-allocated and reached through an indirection,
and `% n` with a runtime `n` cannot become a bit mask.

**One pool per shard, not one shared pool.** A pool has its own mutex, so a
single shared pool would serialize every allocation across all shards and undo
the sharding entirely. **Cost:** n times the memory reserved up front, and a
block freed on one shard cannot be reused by another.

**The accept loop is woken by closing its own socket.** `accept()` blocks, so a
shutdown flag alone is never read and `stop()` hangs forever — the classic
blocking-server bug, and the reason two tests exist that send no traffic at all.
Closing the listening descriptor makes `accept()` fail and the loop exit.
**Cost:** the loop cannot distinguish shutdown from a genuine accept error.

## Correctness

54 tests across five binaries, run in four build configurations on every push:
debug, release, ThreadSanitizer, AddressSanitizer with UBSan.

Tests cover empty, single-element, boundary and malformed input per component.
A happy-path test proves nothing worth mentioning, so the interesting ones are:

- **Every prefix of a valid frame must decode as incomplete.** The test takes a
  well-formed request and truncates it at every byte offset, asserting none is
  read as a message or as garbage. That is what happens on a real network and
  never on localhost.
- **Malformed input is refused before allocation.** An oversized length field, a
  key length larger than the frame holds, an unknown opcode — each rejected
  without reading past the buffer, and a bad frame closes that connection while
  the server keeps serving everyone else.
- **The pooled and unpooled paths must be indistinguishable to a caller.** If
  they differ, the allocator is a correctness bug rather than an optimisation.
- **Blocks must never overlap.** Each is stamped with a distinct value and read
  back, which catches an address calculation that is off by the rounding the
  allocator applies to small block sizes.
- **Keys must spread evenly across shards.** 100,000 keys, asserting no shard
  holds more than twice its fair share — without it, sharding buys the
  complexity and none of the benefit.

A separate labelled stress suite runs under the sanitizers only: 16 threads
against 8 cores on a deliberately small key space, 16 threads sharing 8 pool
blocks, 480 connections opening and closing mid-stream, and 50 server
start/stop cycles. Its job is not to assert much — it is to make a rare
interleaving actually happen. A race that needs an unlucky schedule will not
show up in a test that finishes in ten milliseconds, and re-running a suite
until it fails is not reproduction; it is waiting for luck.

Found defects are recorded in [bugs.md](bugs.md). The one that matters: TSan
reported a data race on `listen_fd_` between `stop()` and the accept loop. All
tests passed without the sanitizer, in hundreds of runs, and the race never
produced a wrong result. It was a plain `int` written by one thread and read by
another. The fix was `std::atomic<int>`.

The lesson, recorded with it: the shutdown flag was made atomic from the start
because it was obviously shared. The descriptor was not, because it felt like a
handle set once at startup. A field's type does not tell you whether it is
shared — only who touches it does. The *guarded by* comment convention applied
to every map and counter was never applied to the Server's own fields, and that
is precisely where the race was.

## Build and run

Requires CMake 3.20+, a C++17 compiler, and Linux. GoogleTest is fetched during
configure; there is nothing else to install.

```sh
cmake --preset release
cmake --build --preset release
ctest --test-dir build/release --output-on-failure
```

Sanitizers — separate builds, since TSan and ASan cannot be combined:

```sh
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
ctest --preset tsan -L stress        # the heavy suite
```

Benchmarks:

```sh
./build/release/bench/bench_store

./build/release/bench/kvserver --port 7777 --shards 512 --threads 8
python3 bench/bench_client.py --port 7777 --connections 8 --ops 20000
```

## Known limitations and trade-offs

These are the boundaries of what was built, not gaps left by accident. Each was
a decision with a reason.

- **The socket benchmark measures the client.** A compiled load generator, or
  pipelining many requests per connection, would be needed to find the server's
  actual ceiling. The C++ stress client gives a lower bound, not a benchmark.
- **Blocking IO with a thread pool, not epoll.** Deliberate — the store was the
  interesting problem, and epoll would move the difficulty into the IO layer —
  but throughput over the network saturates on syscalls and context switches
  long before the shards do.
- **`size()` is approximate.** Summed across shards without a global lock, so
  the number was never true at any single instant. Locking all shards for one
  query would stall the whole store, which is worse.
- **`Pool::deallocate` validates nothing.** A double free, or a pointer from
  elsewhere, corrupts the free list silently. Both checks would cost time on
  exactly the hot path the allocator exists to make fast; ASan catches it, the
  allocator does not.
- **The pool never grows and never returns memory.** Exhaustion returns
  `nullptr` and the caller falls back to `std::string`. Growth would mean a
  second slab, which breaks the single contiguous range that makes block
  addresses trivial to compute.
- **`std::hash` is not randomized**, so crafted keys could in principle be made
  to collide on one shard. In a system exposed to untrusted input, a seeded hash
  such as SipHash would be worth the cost.
- **No persistence, clustering, replication or eviction.** Out of scope from the
  first day, and still out of scope: these are different projects, not harder
  versions of this one.