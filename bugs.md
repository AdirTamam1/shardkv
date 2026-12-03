# Bug log

Real defects found in this project, how they surfaced, and what they were.

---

## Data race on `listen_fd_` between `stop()` and the accept loop

**Symptom**: all 50 tests passed under a normal build. Under
`-fsanitize=thread`, eight `ServerTest` cases reported a data race while the
test body itself passed - the race never produced a wrong result.

**How it surfaced**: ThreadSanitizer, on the first TSan run of the suite.
No test failure, no crash, no flakiness in hundreds of normal runs.

**Reproduction**: deterministic. Every `ServerTest` that constructs a server
reports it, including `StopReturnsWithNoTraffic`, which sends no traffic at
all - so the race is in startup and shutdown, not in request handling.

**Root cause**: `listen_fd_` was a plain `int`. `Server::stop()` writes `-1`
to it from the calling thread (server.cpp:112) while `accept_loop()` reads it
to pass to `accept()` from its own thread (server.cpp:138). Nothing
synchronized the two.

**Why it mattered**: beyond being undefined behaviour, a descriptor that is
closed and then reopened elsewhere in the process could be accepted on by the
loop after it had been handed to something else.

**Fix**: `std::atomic<int> listen_fd_`.

**What I would do differently**: `running_` was made atomic from the start
because it was obviously shared. `listen_fd_` was not, because it felt like
"just a handle set once at startup". The lesson is that a field's type does
not tell you whether it is shared - only who touches it does. The
"guarded by" comment convention I used on every map and counter was never
applied to the Server's fields, and that is exactly where the race was.