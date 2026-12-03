#include "kvstore/server.hpp"

#include "kvstore/protocol.hpp"
#include "kvstore/store.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <thread>
#include <vector>

using namespace kv;

namespace {

// A minimal blocking client, written against the wire format rather than
// against Server, so the test exercises the real protocol path.
class Client {
public:
    explicit Client(std::uint16_t port) {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        EXPECT_GE(fd_, 0);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);

        connected_ = ::connect(fd_, reinterpret_cast<sockaddr*>(&addr),
                               sizeof(addr)) == 0;
    }

    ~Client() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    bool connected() const { return connected_; }

    bool send_raw(const std::vector<std::uint8_t>& bytes) {
        std::size_t sent = 0;
        while (sent < bytes.size()) {
            ssize_t w = ::send(fd_, bytes.data() + sent, bytes.size() - sent, 0);
            if (w <= 0) {
                return false;
            }
            sent += static_cast<std::size_t>(w);
        }
        return true;
    }

    bool send(Opcode op, const std::string& key, const std::string& value) {
        std::vector<std::uint8_t> bytes;
        if (!encode_request(Request{op, key, value}, bytes)) {
            return false;
        }
        return send_raw(bytes);
    }

    // Reads until one complete response has arrived.
    bool receive(Response& out) {
        std::uint8_t chunk[1024];
        while (true) {
            std::size_t consumed = 0;
            DecodeResult r = decode_response(buffer_, out, consumed);
            if (r == DecodeResult::Ok) {
                buffer_.erase(buffer_.begin(),
                              buffer_.begin() + static_cast<std::ptrdiff_t>(consumed));
                return true;
            }
            if (r == DecodeResult::Malformed) {
                return false;
            }
            ssize_t n = ::recv(fd_, chunk, sizeof(chunk), 0);
            if (n <= 0) {
                return false;
            }
            buffer_.insert(buffer_.end(), chunk, chunk + n);
        }
    }

private:
    int fd_ = -1;
    bool connected_ = false;
    std::vector<std::uint8_t> buffer_;
};

// Port 0 asks the OS for a free port, so tests never collide.
struct Fixture {
    Store store{4};
    Server server{store, 0, 4};

    Fixture() { server.start(); }
    ~Fixture() { server.stop(); }

    std::uint16_t port() const { return server.port(); }
};

}  // namespace

TEST(ServerTest, PutThenGetOverTheWire) {
    Fixture f;
    Client c(f.port());
    ASSERT_TRUE(c.connected());

    ASSERT_TRUE(c.send(Opcode::Put, "user:42", "alice"));
    Response r;
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::Ok);

    ASSERT_TRUE(c.send(Opcode::Get, "user:42", ""));
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::Ok);
    EXPECT_EQ(r.value, "alice");
}

TEST(ServerTest, MissingKeyReportsNotFound) {
    Fixture f;
    Client c(f.port());
    ASSERT_TRUE(c.connected());

    ASSERT_TRUE(c.send(Opcode::Get, "nope", ""));
    Response r;
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::NotFound);
}

TEST(ServerTest, DeleteReportsWhetherItRemoved) {
    Fixture f;
    Client c(f.port());
    ASSERT_TRUE(c.connected());

    ASSERT_TRUE(c.send(Opcode::Put, "k", "v"));
    Response r;
    ASSERT_TRUE(c.receive(r));

    ASSERT_TRUE(c.send(Opcode::Delete, "k", ""));
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::Ok);

    ASSERT_TRUE(c.send(Opcode::Delete, "k", ""));
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::NotFound);
}

// Several requests pipelined into one write must all be answered, in order.
TEST(ServerTest, PipelinedRequestsAreAllAnswered) {
    Fixture f;
    Client c(f.port());
    ASSERT_TRUE(c.connected());

    std::vector<std::uint8_t> stream;
    for (int i = 0; i < 10; ++i) {
        std::vector<std::uint8_t> one;
        ASSERT_TRUE(encode_request(
            Request{Opcode::Put, "k" + std::to_string(i), "v" + std::to_string(i)},
            one));
        stream.insert(stream.end(), one.begin(), one.end());
    }
    ASSERT_TRUE(c.send_raw(stream));

    for (int i = 0; i < 10; ++i) {
        Response r;
        ASSERT_TRUE(c.receive(r)) << "no response for request " << i;
        EXPECT_EQ(r.status, Status::Ok);
    }

    EXPECT_EQ(f.store.size(), 10u);
}

// A frame split across two writes is the normal case on a real network.
TEST(ServerTest, RequestSplitAcrossWritesIsReassembled) {
    Fixture f;
    Client c(f.port());
    ASSERT_TRUE(c.connected());

    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(encode_request(Request{Opcode::Put, "split", "value"}, bytes));

    const std::size_t half = bytes.size() / 2;
    ASSERT_TRUE(c.send_raw({bytes.begin(), bytes.begin() + half}));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ASSERT_TRUE(c.send_raw({bytes.begin() + half, bytes.end()}));

    Response r;
    ASSERT_TRUE(c.receive(r));
    EXPECT_EQ(r.status, Status::Ok);
    EXPECT_EQ(*f.store.get("split"), "value");
}

// A garbage length field must drop the connection, not crash the server.
TEST(ServerTest, MalformedFrameClosesConnectionAndServerSurvives) {
    Fixture f;
    {
        Client bad(f.port());
        ASSERT_TRUE(bad.connected());
        ASSERT_TRUE(bad.send_raw({0xFF, 0xFF, 0xFF, 0xFF}));

        Response r;
        EXPECT_FALSE(bad.receive(r)) << "server should have closed the connection";
    }

    // The server must still serve a new client.
    Client good(f.port());
    ASSERT_TRUE(good.connected());
    ASSERT_TRUE(good.send(Opcode::Put, "after", "ok"));
    Response r;
    ASSERT_TRUE(good.receive(r));
    EXPECT_EQ(r.status, Status::Ok);
}

TEST(ServerTest, ConcurrentClientsAllSucceed) {
    Fixture f;
    constexpr int kClients = 8;
    constexpr int kPerClient = 100;

    std::vector<std::thread> threads;
    std::atomic<int> failures{0};

    for (int t = 0; t < kClients; ++t) {
        threads.emplace_back([&f, &failures, t] {
            Client c(f.port());
            if (!c.connected()) {
                ++failures;
                return;
            }
            for (int i = 0; i < kPerClient; ++i) {
                const std::string key = "t" + std::to_string(t) + ":" + std::to_string(i);
                if (!c.send(Opcode::Put, key, "v")) {
                    ++failures;
                    return;
                }
                Response r;
                if (!c.receive(r) || r.status != Status::Ok) {
                    ++failures;
                    return;
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(f.store.size(), static_cast<std::size_t>(kClients * kPerClient));
}

// stop() must return even with no traffic: accept() is blocked and has to be
// woken by closing the listening socket.
TEST(ServerTest, StopReturnsWithNoTraffic) {
    Store store{2};
    Server server{store, 0, 2};
    server.start();
    server.stop();
    SUCCEED();
}

TEST(ServerTest, StopIsIdempotent) {
    Store store{2};
    Server server{store, 0, 2};
    server.start();
    server.stop();
    server.stop();
    SUCCEED();
}