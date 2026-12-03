// Runs the store behind a TCP server. Exists so the Python load generator has
// something to talk to.

#include "kvstore/server.hpp"
#include "kvstore/store.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }
}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = 7777;
    std::size_t shards = 512;
    std::size_t threads = 8;
    bool use_pool = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--shards" && i + 1 < argc) {
            shards = static_cast<std::size_t>(std::atoi(argv[++i]));
        } else if (arg == "--threads" && i + 1 < argc) {
            threads = static_cast<std::size_t>(std::atoi(argv[++i]));
        } else if (arg == "--pool") {
            use_pool = true;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--port N] [--shards N] [--threads N] [--pool]\n",
                         argv[0]);
            return 1;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    kv::Store store(shards, use_pool);
    kv::Server server(store, port, threads);
    server.start();

    std::printf("listening on 127.0.0.1:%u  shards=%zu threads=%zu pool=%s\n",
                server.port(), shards, threads, use_pool ? "on" : "off");
    std::fflush(stdout);

    while (!g_stop) {
        pause();
    }

    std::printf("\nstopping\n");
    server.stop();
    return 0;
}