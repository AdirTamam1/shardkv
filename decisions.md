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