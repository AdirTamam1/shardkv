#pragma once

#include "kvstore/store.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace kv {

// A blocking-IO TCP server: an accept loop hands each connection to a thread
// from a fixed pool. Not epoll - the point of this project is the store, and
// a thread pool is enough to generate load against it.
//
// Owns sockets and threads. Knows nothing about storage semantics beyond
// calling into Store, and nothing about the wire format beyond calling into
// Protocol.
class Server {
public:
    // port 0 asks the OS for any free port; port() reports which.
    Server(Store& store, std::uint16_t port, std::size_t thread_count);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Binds, listens, and starts the worker threads. Throws on failure.
    void start();

    // Closes the listening socket, which is what wakes the accept loop, then
    // drains the queue and joins every worker. Safe to call twice.
    void stop();

    std::uint16_t port() const { return port_; }

private:
    void accept_loop();
    void worker_loop();
    void handle_connection(int fd);

    Store& store_;  // not owned
    std::uint16_t port_;
    const std::size_t thread_count_;

    std::atomic<int> listen_fd_{-1};

    std::atomic<bool> running_{false};

    std::thread acceptor_;
    std::vector<std::thread> workers_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;

    // guarded by queue_mutex_
    std::queue<int> pending_;
};

}  // namespace kv