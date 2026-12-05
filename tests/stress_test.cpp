// Stress tests: longer and heavier than the unit tests, and excluded from the
// default ctest run. Their job is not to assert much - it is to give the
// sanitizers enough concurrent traffic that a rare interleaving actually
// happens. A clean pass here without a sanitizer proves very little.
//
// Run with: ctest --preset tsan -L stress

#include "kvstore/pool.hpp"
#include "kvstore/server.hpp"
#include "kvstore/store.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace kv;

namespace {

constexpr int kThreads = 16;  // deliberately more than the 8 cores
constexpr int kOpsPerThread = 200000;

}  // namespace

// Mixed workload on one store: puts, gets and erases on overlapping key ranges,
// so threads collide on the same shards and the same keys.
TEST(StressTest, MixedWorkloadOnSharedKeys) {
    Store store(16, /*use_pool=*/true, 256, 2048);

    // A small key space shared by every thread, so collisions are the norm
    // rather than the exception.
    constexpr int kKeySpace = 500;

    std::atomic<int> mismatches{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&store, &mismatches, t] {
            std::mt19937 rng(static_cast<unsigned>(t));
            std::uniform_int_distribution<int> key_dist(0, kKeySpace - 1);
            std::uniform_int_distribution<int> op_dist(0, 99);

            for (int i = 0; i < kOpsPerThread; ++i) {
                const std::string key = "k" + std::to_string(key_dist(rng));
                const int op = op_dist(rng);

                if (op < 50) {
                    store.put(key, "value-" + std::to_string(t));
                } else if (op < 90) {
                    auto v = store.get(key);
                    // Any value another thread could have written starts with
                    // "value-"; anything else means we read a torn or stale
                    // block.
                    if (v && v->rfind("value-", 0) != 0) {
                        ++mismatches;
                    }
                } else {
                    store.erase(key);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(mismatches.load(), 0) << "a read returned something never written";
    EXPECT_LE(store.size(), static_cast<std::size_t>(kKeySpace));
}

// Allocation churn: far more threads than blocks, so the free list is
// contended continuously and exhaustion happens constantly.
TEST(StressTest, PoolUnderSustainedContention) {
    constexpr std::size_t kBlockSize = 128;
    Pool pool(kBlockSize, kThreads / 2);  // half as many blocks as threads

    std::atomic<int> overlaps{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&pool, &overlaps, t] {
            const auto marker = static_cast<unsigned char>(t);
            for (int i = 0; i < kOpsPerThread; ++i) {
                void* p = pool.allocate();
                if (p == nullptr) {
                    continue;  // exhausted; expected under this ratio
                }
                // Stamp the block, then check the stamp survived. If another
                // thread holds the same block, this catches it.
                std::memset(p, marker, kBlockSize);
                if (*static_cast<unsigned char*>(p) != marker) {
                    ++overlaps;
                }
                pool.deallocate(p);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(overlaps.load(), 0) << "two threads held the same block";
    EXPECT_EQ(pool.in_use(), 0u) << "blocks leaked";
}

// Connections opening and closing while requests are in flight, which is what
// exercises the accept loop and the worker queue together.
TEST(StressTest, ServerUnderConnectionChurn) {
    Store store(16, /*use_pool=*/false);
    Server server(store, 0, 8);
    server.start();
    const std::uint16_t port = server.port();

    constexpr int kClients = 16;
    constexpr int kConnectionsEach = 100;
    constexpr int kRequestsEach = 200;

    std::atomic<int> failures{0};
    // Counting completed requests is what stops this test passing quietly
    // after doing almost nothing.
    std::atomic<int> completed{0};

    std::vector<std::thread> threads;
    threads.reserve(kClients);

    for (int c = 0; c < kClients; ++c) {
        threads.emplace_back([port, c, &failures, &completed] {
            for (int conn = 0; conn < kConnectionsEach; ++conn) {
                int fd = ::socket(AF_INET, SOCK_STREAM, 0);
                if (fd < 0) {
                    ++failures;
                    return;
                }

                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                addr.sin_port = htons(port);

                if (::connect(fd, reinterpret_cast<sockaddr*>(&addr),
                              sizeof(addr)) != 0) {
                    ::close(fd);
                    ++failures;
                    return;
                }

                for (int r = 0; r < kRequestsEach; ++r) {
                    const std::string key =
                        "c" + std::to_string(c) + ":" + std::to_string(r);
                    const std::string value = "v";

                    // [ length ][ opcode ][ key_len ][ key ][ value ]
                    std::vector<std::uint8_t> frame;
                    const std::uint32_t body = 3 + key.size() + value.size();
                    frame.push_back(static_cast<std::uint8_t>(body >> 24));
                    frame.push_back(static_cast<std::uint8_t>(body >> 16));
                    frame.push_back(static_cast<std::uint8_t>(body >> 8));
                    frame.push_back(static_cast<std::uint8_t>(body));
                    frame.push_back(1);  // Put
                    frame.push_back(static_cast<std::uint8_t>(key.size() >> 8));
                    frame.push_back(static_cast<std::uint8_t>(key.size()));
                    frame.insert(frame.end(), key.begin(), key.end());
                    frame.insert(frame.end(), value.begin(), value.end());

                    if (::send(fd, frame.data(), frame.size(), MSG_NOSIGNAL) < 0) {
                        ++failures;
                        break;
                    }

                    std::uint8_t reply[8];
                    if (::recv(fd, reply, sizeof(reply), 0) <= 0) {
                        ++failures;
                        break;
                    }
                    ++completed;
                }

                // Close mid-stream half the time, so the server sees abrupt
                // disconnects as well as clean ones.
                if (conn % 2 == 0) {
                    ::shutdown(fd, SHUT_RDWR);
                }
                ::close(fd);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    server.stop();
    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(completed.load(), kClients * kConnectionsEach * kRequestsEach)
        << "requests were skipped silently";
}

// Starting and stopping repeatedly, which is where the listen_fd_ race lived.
TEST(StressTest, RepeatedStartStop) {
    for (int i = 0; i < 50; ++i) {
        Store store(4);
        Server server(store, 0, 4);
        server.start();
        server.stop();
    }
    SUCCEED();
}