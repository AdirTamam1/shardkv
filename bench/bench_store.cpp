// In-process benchmark: measures Store itself, with no socket and no syscalls
// in the hot path. These are not server throughput numbers.

#include "kvstore/store.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace kv;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kRuns = 5;
constexpr int kTotalOps = 1600000;  // split across threads
constexpr int kWarmupOps = 20000;

struct Run {
    double ops_per_sec;
    double seconds;
    std::size_t pooled;
};

struct Result {
    double median_ops, min_ops, max_ops, median_seconds;
    std::size_t pooled;
};

std::vector<std::string> make_keys(int count, int thread_id) {
    std::vector<std::string> keys;
    keys.reserve(count);
    for (int i = 0; i < count; ++i) {
        keys.push_back("t" + std::to_string(thread_id) + ":key:" + std::to_string(i));
    }
    return keys;
}

// total_ops is split across threads, so adding threads cuts the time rather
// than adding work. Each key is written once, then read back once.
Run run_once(std::size_t shards, bool use_pool, int thread_count, int total_ops,
             std::size_t blocks_per_shard) {
    Store store(shards, use_pool, Store::kDefaultBlockSize, blocks_per_shard);
    const int per_thread = total_ops / thread_count;

    std::vector<std::vector<std::string>> keys;
    keys.reserve(thread_count);
    for (int t = 0; t < thread_count; ++t) {
        keys.push_back(make_keys(per_thread, t));
    }

    const std::string value(64, 'v');

    // Warm up, so the timed section is not measuring first-touch page faults
    // or the map growing its bucket array.
    for (int i = 0; i < kWarmupOps && i < per_thread; ++i) {
        store.put(keys[0][i], value);
    }

    std::atomic<bool> go{false};
    std::atomic<std::size_t> sink{0};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);

    for (int t = 0; t < thread_count; ++t) {
        threads.emplace_back([&, t] {
            // Spin until every thread is ready, so thread creation stays
            // outside the measured window.
            while (!go.load(std::memory_order_acquire)) {
            }
            for (int i = 0; i < per_thread; ++i) {
                store.put(keys[t][i], value);
            }
            std::size_t local = 0;
            for (int i = 0; i < per_thread; ++i) {
                auto v = store.get(keys[t][i]);
                if (v) {
                    local += v->size();  // consume the result
                }
            }
            sink.fetch_add(local, std::memory_order_relaxed);
        });
    }

    const auto start = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto& th : threads) {
        th.join();
    }
    const auto end = Clock::now();

    // Without this the optimiser is free to delete the reads entirely.
    if (sink.load() == 0) {
        std::fputs("unexpected: no values read\n", stderr);
    }

    const double seconds = std::chrono::duration<double>(end - start).count();
    const double ops = static_cast<double>(per_thread) * thread_count * 2;
    return Run{ops / seconds, seconds, store.pooled_count()};
}

Result measure(std::size_t shards, bool use_pool, int thread_count,
               int total_ops = kTotalOps,
               std::size_t blocks_per_shard = Store::kDefaultBlocksPerShard) {
    std::vector<Run> runs;
    runs.reserve(kRuns);
    for (int r = 0; r < kRuns; ++r) {
        runs.push_back(run_once(shards, use_pool, thread_count, total_ops,
                                blocks_per_shard));
    }
    std::sort(runs.begin(), runs.end(),
              [](const Run& a, const Run& b) { return a.ops_per_sec < b.ops_per_sec; });
    return Result{runs[kRuns / 2].ops_per_sec, runs.front().ops_per_sec,
                  runs.back().ops_per_sec, runs[kRuns / 2].seconds,
                  runs[kRuns / 2].pooled};
}

void header(const char* title) {
    std::printf("\n%s\n", title);
    std::printf("%-26s %12s %12s %12s %9s %10s\n", "config", "median", "min",
                "max", "seconds", "pooled");
}

void row(const char* label, const Result& r) {
    std::printf("%-26s %12.0f %12.0f %12.0f %9.3f %10zu\n", label, r.median_ops,
                r.min_ops, r.max_ops, r.median_seconds, r.pooled);
}

}  // namespace

int main() {
    std::printf("in-process Store benchmark (no sockets)\n");
    std::printf("hardware threads: %u\n", std::thread::hardware_concurrency());
    std::printf("workload: %d puts split across threads, each key read back "
                "once; 64-byte values\n", kTotalOps);
    std::printf("runs per configuration: %d, median reported, ops/sec\n", kRuns);
    std::printf("'pooled' counts values that took the pool path; zero means "
                "the pool was never exercised\n");

    header("sharded locking vs single mutex (8 threads)");
    row("1 shard (one mutex)", measure(1, false, 8));
    row("64 shards", measure(64, false, 8));

    header("pool vs new/delete (64 shards, 8 threads)");
    row("new/delete", measure(64, false, 8));
    // 1.6M keys over 64 shards is 25k per shard; 40k leaves headroom so the
    // pool never falls back and the comparison measures the pool itself.
    row("pool (40k blocks/shard)", measure(64, true, 8, kTotalOps, 40000));
    row("pool (4k blocks/shard)", measure(64, true, 8, kTotalOps, 4096));

        header("thread scaling (512 shards, fixed total work)");
    for (int t : {1, 2, 4, 8}) {
        char label[64];
        std::snprintf(label, sizeof(label), "%d thread%s", t, t == 1 ? "" : "s");
        row(label, measure(512, false, t));
    }
    
    header("shard count sweep (8 threads)");
    for (std::size_t n : {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048}) {
        char label[64];
        std::snprintf(label, sizeof(label), "%zu shards", n);
        row(label, measure(n, false, 8));
    }

    return 0;
}