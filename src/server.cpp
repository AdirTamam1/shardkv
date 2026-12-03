#include "kvstore/server.hpp"

#include "kvstore/protocol.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

namespace kv {

namespace {

// Reads up to n bytes. Returns 0 on clean close, -1 on error.
ssize_t read_some(int fd, std::uint8_t* buf, std::size_t n) {
    while (true) {
        ssize_t r = ::recv(fd, buf, n, 0);
        if (r < 0 && errno == EINTR) {
            continue;  // interrupted by a signal, not an error
        }
        return r;
    }
}

// send() may write fewer bytes than asked; a partial write is not an error.
bool write_all(int fd, const std::uint8_t* buf, std::size_t n) {
    std::size_t sent = 0;
    while (sent < n) {
        ssize_t w = ::send(fd, buf + sent, n - sent, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        sent += static_cast<std::size_t>(w);
    }
    return true;
}

}  // namespace

Server::Server(Store& store, std::uint16_t port, std::size_t thread_count)
    : store_(store), port_(port), thread_count_(thread_count) {
    if (thread_count == 0) {
        throw std::invalid_argument("thread_count must be at least 1");
    }
}

Server::~Server() {
    stop();
}

void Server::start() {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        throw std::system_error(errno, std::generic_category(), "socket");
    }

    // Without SO_REUSEADDR, a restart fails for a minute or so while the old
    // socket sits in TIME_WAIT.
    int yes = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port_);

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        throw std::system_error(errno, std::generic_category(), "bind");
    }

    // With port 0 the OS picked one; ask which, so tests can connect.
    socklen_t len = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port_ = ntohs(addr.sin_port);
    }

    if (::listen(listen_fd_, 128) < 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        throw std::system_error(errno, std::generic_category(), "listen");
    }

    running_ = true;

    workers_.reserve(thread_count_);
    for (std::size_t i = 0; i < thread_count_; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
    acceptor_ = std::thread([this] { accept_loop(); });
}

void Server::stop() {
    if (!running_.exchange(false)) {
        return;  // already stopped, or never started
    }

    // Closing the listening socket is what unblocks accept().
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }

    if (acceptor_.joinable()) {
        acceptor_.join();
    }

    // Wake every worker so it can see running_ == false and exit.
    queue_cv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) {
            w.join();
        }
    }
    workers_.clear();

    // Any connection accepted but never handled still owns a descriptor.
    std::lock_guard<std::mutex> lock(queue_mutex_);
    while (!pending_.empty()) {
        ::close(pending_.front());
        pending_.pop();
    }
}

void Server::accept_loop() {
    while (running_) {
        int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;  // listening socket closed, or a real error
        }

        // Small requests should not wait for Nagle's algorithm.
        int yes = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            pending_.push(fd);
        }
        queue_cv_.notify_one();
    }
}

void Server::worker_loop() {
    while (true) {
        int fd = -1;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return !running_ || !pending_.empty(); });

            if (!running_ && pending_.empty()) {
                return;
            }
            fd = pending_.front();
            pending_.pop();
        }
        handle_connection(fd);
    }
}

void Server::handle_connection(int fd) {
    std::vector<std::uint8_t> buffer;
    std::uint8_t chunk[4096];

    while (running_) {
        ssize_t r = read_some(fd, chunk, sizeof(chunk));
        if (r <= 0) {
            break;  // clean close or error
        }
        buffer.insert(buffer.end(), chunk, chunk + r);

        // One read can carry several messages, or part of one.
        while (true) {
            Request request;
            std::size_t consumed = 0;
            DecodeResult result = decode_request(buffer, request, consumed);

            if (result == DecodeResult::Incomplete) {
                break;  // wait for more bytes
            }
            if (result == DecodeResult::Malformed) {
                ::close(fd);
                return;  // this stream cannot be recovered
            }

            buffer.erase(buffer.begin(),
                         buffer.begin() + static_cast<std::ptrdiff_t>(consumed));

            Response response;
            switch (request.opcode) {
                case Opcode::Put:
                    store_.put(request.key, request.value);
                    response.status = Status::Ok;
                    break;
                case Opcode::Get: {
                    auto value = store_.get(request.key);
                    if (value) {
                        response.status = Status::Ok;
                        response.value = *value;
                    } else {
                        response.status = Status::NotFound;
                    }
                    break;
                }
                case Opcode::Delete:
                    response.status =
                        store_.erase(request.key) ? Status::Ok : Status::NotFound;
                    break;
            }

            std::vector<std::uint8_t> out;
            if (!encode_response(response, out) ||
                !write_all(fd, out.data(), out.size())) {
                ::close(fd);
                return;
            }
        }
    }

    ::close(fd);
}

}  // namespace kv