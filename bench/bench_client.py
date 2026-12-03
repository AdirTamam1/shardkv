#!/usr/bin/env python3
"""Load generator for the kvstore server.

Measures the server end to end: sockets, syscalls, protocol decoding and the
store. These numbers are lower than the in-process benchmark by design - that
one measures the store alone. A throughput figure is meaningless unless it
says which of the two it is.

Usage:
    python3 bench_client.py --port 7777 --connections 8 --ops 20000
"""

import argparse
import socket
import statistics
import struct
import sys
import threading
import time

PUT, GET, DELETE = 1, 2, 3
OK, NOT_FOUND, ERROR = 0, 1, 2


def encode_request(opcode: int, key: bytes, value: bytes = b"") -> bytes:
    """[ length: 4 ][ opcode: 1 ][ key_len: 2 ][ key ][ value ], big-endian."""
    body = struct.pack("!BH", opcode, len(key)) + key + value
    return struct.pack("!I", len(body)) + body


def recv_exactly(sock: socket.socket, n: int) -> bytes:
    """recv returns what is available, not what was asked for."""
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("server closed the connection")
        buf += chunk
    return bytes(buf)


def read_response(sock: socket.socket) -> tuple[int, bytes]:
    length = struct.unpack("!I", recv_exactly(sock, 4))[0]
    body = recv_exactly(sock, length)
    return body[0], body[1:]


class Worker(threading.Thread):
    def __init__(self, port: int, ops: int, value_size: int, worker_id: int,
                 start_gate: threading.Barrier):
        super().__init__()
        self.port = port
        self.ops = ops
        self.value = b"v" * value_size
        self.worker_id = worker_id
        self.start_gate = start_gate
        self.latencies_us: list[float] = []
        self.error: str | None = None

    def run(self) -> None:
        try:
            sock = socket.create_connection(("127.0.0.1", self.port))
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError as exc:
            self.error = f"connect failed: {exc}"
            self.start_gate.wait()
            return

        with sock:
            # Warm up: first requests pay for TCP window growth and page faults.
            for i in range(min(200, self.ops)):
                sock.sendall(encode_request(PUT, f"warm:{self.worker_id}:{i}".encode(),
                                            self.value))
                read_response(sock)

            # Every worker starts timing at the same moment.
            self.start_gate.wait()

            try:
                for i in range(self.ops):
                    key = f"w{self.worker_id}:key:{i}".encode()

                    t0 = time.perf_counter()
                    sock.sendall(encode_request(PUT, key, self.value))
                    status, _ = read_response(sock)
                    t1 = time.perf_counter()
                    if status != OK:
                        self.error = f"put returned status {status}"
                        return
                    self.latencies_us.append((t1 - t0) * 1e6)

                    t0 = time.perf_counter()
                    sock.sendall(encode_request(GET, key))
                    status, value = read_response(sock)
                    t1 = time.perf_counter()
                    if status != OK or value != self.value:
                        self.error = f"get returned status {status}, {len(value)} bytes"
                        return
                    self.latencies_us.append((t1 - t0) * 1e6)
            except (OSError, ConnectionError) as exc:
                self.error = str(exc)


def percentile(sorted_values: list[float], p: float) -> float:
    if not sorted_values:
        return float("nan")
    k = (len(sorted_values) - 1) * p
    lo, hi = int(k), min(int(k) + 1, len(sorted_values) - 1)
    return sorted_values[lo] + (sorted_values[hi] - sorted_values[lo]) * (k - lo)


def run_once(port: int, connections: int, ops: int, value_size: int) -> dict:
    gate = threading.Barrier(connections + 1)
    workers = [Worker(port, ops, value_size, i, gate) for i in range(connections)]

    for w in workers:
        w.start()

    gate.wait()                  # released once every worker has warmed up
    start = time.perf_counter()
    for w in workers:
        w.join()
    elapsed = time.perf_counter() - start

    errors = [w.error for w in workers if w.error]
    latencies = sorted(lat for w in workers for lat in w.latencies_us)

    return {
        "elapsed_s": elapsed,
        "ops": len(latencies),
        "ops_per_sec": len(latencies) / elapsed if elapsed > 0 else 0.0,
        "p50_us": percentile(latencies, 0.50),
        "p99_us": percentile(latencies, 0.99),
        "p999_us": percentile(latencies, 0.999),
        "errors": errors,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--connections", type=int, default=8)
    parser.add_argument("--ops", type=int, default=20000,
                        help="put+get pairs per connection")
    parser.add_argument("--value-size", type=int, default=64)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()

    print(f"server: 127.0.0.1:{args.port}")
    print(f"connections: {args.connections}, {args.ops} put+get pairs each, "
          f"{args.value_size}-byte values")
    print(f"runs: {args.runs}, median reported")
    print("latency is per request, round trip, including the server's work")
    print()

    results = []
    for run in range(args.runs):
        r = run_once(args.port, args.connections, args.ops, args.value_size)
        if r["errors"]:
            print(f"run {run + 1} failed: {r['errors'][0]}", file=sys.stderr)
            return 1
        results.append(r)
        print(f"  run {run + 1}: {r['ops_per_sec']:>10,.0f} ops/sec   "
              f"p50 {r['p50_us']:>7.1f}us   p99 {r['p99_us']:>8.1f}us")

    throughputs = sorted(r["ops_per_sec"] for r in results)
    median_run = sorted(results, key=lambda r: r["ops_per_sec"])[len(results) // 2]

    print()
    print(f"throughput  median {statistics.median(throughputs):,.0f} ops/sec  "
          f"(min {throughputs[0]:,.0f}, max {throughputs[-1]:,.0f})")
    print(f"latency     p50 {median_run['p50_us']:.1f}us  "
          f"p99 {median_run['p99_us']:.1f}us  "
          f"p99.9 {median_run['p999_us']:.1f}us")
    return 0


if __name__ == "__main__":
    sys.exit(main())