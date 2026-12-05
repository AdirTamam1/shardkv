# Design decisions

## `get` returns `std::optional<std::string>` by value

**Context**: lookups must be safe under concurrent access. A reference or
pointer into the map would outlive the lock that protects it.
**Options**: `const std::string&` into the map; `const std::string*` with
`nullptr` for missing; `bool` + out-parameter; `std::optional` by value;
a callback invoked under the lock.
**Chose**: `std::optional<std::string>` by value. The copy is made while the
mutex is held, so what the caller gets belongs to the caller. `optional` also
distinguishes a missing key from a key whose value is the empty string, which
a bare `std::string` cannot.
**Cost**: one copy of the value on every successful read. If this shows up in
benchmarks, the callback variant recovers it.

## One `std::mutex` guarding one map

**Context**: step 1 baseline. Correctness first, measured against later.
**Options**: single mutex; `shared_mutex`; N shards each with its own lock.
**Chose**: a single `std::mutex`. Obviously correct and easy to reason about.
**Cost**: every operation serializes, including reads that do not conflict.
This will not scale past roughly one thread. Kept behind a flag in step 2 as
the baseline both locking strategies are measured against.

## `size()` is approximate from step 2 onward

**Context**: with N shards there is no atomic snapshot across them.
**Options**: lock every shard to read a consistent total; keep an atomic
counter; accept an approximate value.
**Chose**: approximate. Summing shard sizes without a global lock returns a
number that was never true at any single instant.
**Cost**: callers cannot rely on `size()` for exact accounting. Locking all
shards would stall the whole store for one query, which is worse.


## Shard count is a runtime parameter, not a compile-time constant

**Context**: the single-mutex baseline must stay in the tree, and benchmarks
need to sweep shard counts to answer "why 16 and not 8".
**Options**: `constexpr` count with a second build configuration; a template
parameter; a runtime constructor argument.
**Chose**: a constructor argument, defaulting to 16. `Store(1)` is exactly the
step 1 single-mutex design, so both locking strategies are measured in one run.
**Cost**: `std::array` became `std::vector<std::unique_ptr<Shard>>`, so shards
are heap-allocated and reached through a pointer indirection. `% n` with a
runtime `n` is also slower than `% 16` with a constant, which the compiler can
turn into a bit mask. Both costs are measured in step 5.

## Shards are held by `unique_ptr`

**Context**: `Shard` contains a `std::mutex`, which is neither copyable nor
movable, so `std::vector<Shard>` does not compile - growing a vector relocates
its elements.
**Options**: `std::array` with a compile-time count; `std::deque<Shard>`, which
does not relocate; `std::vector<std::unique_ptr<Shard>>`.
**Chose**: `unique_ptr`. The vector moves pointers, the shards stay put.
**Cost**: one extra indirection per operation, and shards are scattered in
memory rather than contiguous.

## Pool returns nullptr when exhausted rather than growing

**Context**: a fixed-size block allocator can either grow or refuse.
**Options**: allocate a second slab; throw; return nullptr.
**Chose**: return nullptr. Growth means a second slab, which breaks the single
contiguous range that makes block addresses trivial to compute, and forces
deallocate to work out which slab a block came from. Growth policy is a
different component, deliberately out of scope.
**Cost**: callers must handle exhaustion and fall back to the normal path.

## deallocate does not validate its argument

**Context**: a double free, or a pointer from elsewhere, corrupts the free list
silently - the block appears twice and two callers receive it.
**Options**: check the pointer lies within the slab and is block-aligned; keep
a bitmap of allocated blocks; validate nothing.
**Chose**: validate nothing. Both checks cost time on the hot path that the
pool exists to make fast.
**Cost**: misuse is undefined behaviour rather than a clear error. ASan in
step 6 is what catches it, not the allocator itself.

## Values live in pool blocks; oversized values fall back to std::string

**Context**: the pool is pointless unless the store actually allocates
through it, and values have no fixed upper size.
**Options**: pool only; an STL-conforming allocator given to std::string;
pool with a std::string fallback.
**Chose**: pool with fallback. A value that fits a block is copied into one;
anything larger, or any value when the pool is dry, takes the string path.
An STL allocator would be more elegant but buries the allocator in template
machinery where it cannot be measured on its own.
**Cost**: each entry carries both a block pointer and a std::string, so an
entry is larger than it needs to be. Two code paths must stay in agreement,
which is what the pooled-vs-unpooled equivalence test exists to check.

## One pool per shard, not one shared pool

**Context**: a pool has its own mutex, so a shared pool would serialize every
allocation across all shards.
**Options**: one global pool; one pool per shard; thread-local pools.
**Chose**: one per shard. Allocation contends exactly as much as the shard
already does, and no more.
**Cost**: n times the memory reserved up front, and a block freed on one shard
cannot be reused by another.

## Blocking IO with a thread pool, not epoll

**Context**: the server exists to generate load against the store, not to be
the interesting part of the project.
**Options**: thread per connection; a fixed thread pool with blocking IO;
epoll with a single event loop.
**Chose**: a fixed pool. Thread per connection collapses at a few thousand
connections; epoll is the right answer for a real server but moves the
difficulty into the IO layer, which is not what this project is measuring.
**Cost**: throughput saturates on syscalls and context switches well before
the shards do. Step 5 measures the store in-process and through the socket
separately, so a number is never ambiguous about which it describes.

## The accept loop is woken by closing its own socket

**Context**: accept() blocks, so a shutdown flag alone never gets read and
stop() hangs forever.
**Options**: a self-pipe; a non-blocking socket with a poll timeout; closing
the listening socket.
**Chose**: close the socket. accept() fails, the loop exits, stop() returns.
**Cost**: the loop cannot distinguish "we are shutting down" from a genuine
accept error, so it treats both as a reason to stop.

## The socket benchmark measures the client, not the server

**Context**: the Python load generator reports ~9,000 ops/sec with p50 827us,
against 5.7M ops/sec for the same store measured in-process.
**Why the gap**: the client is synchronous - send one request, wait for the
reply, send the next - so throughput is bounded by round-trip latency, not by
the server. 827us per request across 8 connections works out to ~9,700 ops/sec,
which is what was measured. Python's GIL serializes the per-request work on top
of that.
**What this number is**: the rate this client can generate load, not the rate
the server can serve. Reporting it as server throughput would be false.
**What would measure the server**: a compiled load generator, or pipelining
many requests per connection instead of request-response.

## Stress tests are separate from the unit tests and labelled

**Context**: a race that needs a rare interleaving will not show up in a test
that finishes in ten milliseconds.
**Options**: raise the thread and iteration counts in the existing tests; run
the suite repeatedly until something fails; a separate labelled stress suite.
**Chose**: a separate suite, 16 threads against 8 cores, run only under the
sanitizers in CI. Re-running until failure is not reproduction - it is waiting
for luck.
**Cost**: ~14 seconds added to the TSan and ASan CI jobs, and the stress tests
are not run by `ctest` with no arguments, so they can rot unnoticed if CI
stops running them.

## A silent stress test is worse than no stress test

**Context**: the first version of the server stress test passed in 130ms, which
was impossible for the traffic it claimed to generate. It turned out to be
plausible - but only a request counter could show that.
**Fix**: every stress test now asserts on work completed, not just on absence
of failure. `completed == clients * connections * requests` is what stops the
test passing quietly after doing nothing.