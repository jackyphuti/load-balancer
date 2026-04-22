# Layer 4/7 Load Balancer (Asio, C++)

This project is a production-oriented TCP load balancer with:

- Weighted round-robin
- Health checks + circuit breaker
- Connection/read/write timeouts
- Drain-time graceful shutdown
- Dynamic backend configuration from JSON (`nlohmann/json`)
- TLS termination (client-side)
- Sticky session persistence (header/cookie/IP fallback)
- HTTP metrics endpoint

## System Architecture

1. Client connects to the listener defined in config.
2. If TLS is enabled, the balancer performs server-side TLS handshake and decrypts traffic.
3. Session reads initial request bytes and extracts sticky key from:
   - Configured header (for example `x-session-id`)
   - Cookie `LBSTICKY`
   - Client IP fallback
4. Backend is selected using sticky mapping first, then weighted round-robin.
5. Session proxies bytes in both directions asynchronously.
6. Health-check thread probes each backend every 10 seconds.
7. Consecutive failures open backend circuit for a cooldown window.
8. Metrics endpoint exposes active sessions, backend state, circuit state, and timeout counters.

## Weighted Round-Robin Logic

The selector builds a weighted ring from backend weights and walks that ring cyclically:

- Weight 3 backend appears three times in the ring while weight 1 appears once.
- The next ring slot is tried on each new client session.
- Unhealthy or circuit-open backends are skipped.
- If all are unavailable, selection returns empty and the client is closed.

See implementation in `src/backend_pool.cpp` and `include/backend_pool.hpp`.

## Step 1: Decouple Configuration (JSON)

The balancer reads runtime configuration at startup from `config/config.json` using `nlohmann/json`.

This means you can change:

- listen port
- backend hosts and ports
- weights
- timeout and circuit settings

without recompiling C++.

Default file:

- `config/config.json`

You can pass a config path explicitly:

```bash
./build/layer4_lb config/config.json
```

or:

```bash
./build/layer4_lb config/lb.json
```

Backends are no longer hardcoded in C++.

## Step 2: Set Up the Listener (Front Door)

Your load balancer binds to a public entry port, for example `0.0.0.0:8080`.

Your teammates should point their frontend requests to:

- `http://<your-laptop-ip>:8080`

They do not need to know backend ports like `8001` or `8002`.

## Step 3: Layer 4 Relay Pipe

For every incoming connection, the balancer:

1. Accepts the client connection.
2. Selects a healthy backend (weighted round-robin + health/circuit rules).
3. Opens a new upstream socket to that backend.
4. Relays bytes both directions asynchronously:
   - client -> backend
   - backend -> client

This is a reverse proxy at Layer 4: it forwards TCP payloads.

## Step 4: "Bros" Integration Test (FastAPI)

Use this exact test flow:

1. Jared runs his FastAPI backend on port `8001`.
2. Njabulo runs his FastAPI backend on port `8002`.
3. You update `config/config.json` backends with their real IP addresses.
4. Start balancer and browse/curl `http://<your-laptop-ip>:8080`.

Expected result: traffic alternates (or follows configured weights) across both backends.

## Health Checks + Circuit Breaker

- A dedicated thread loops while `running_` is true.
- Every 10 seconds, it attempts a TCP connect to each backend endpoint.
- Successful connect -> reset failures and close the circuit.
- Failure/exception -> increment failure count.
- After `failure_threshold` consecutive failures (default 3), circuit opens for `open_for` (default 30 seconds).
- Open-circuit backends are temporarily excluded from routing.

See `LoadBalancer::health_loop` and `probe_backend` in `src/load_balancer.cpp`.

## Connection, Read, and Write Timeouts

Each proxy session enforces timeouts with `asio::steady_timer`:

- Connect timeout default: 3s
- Read timeout default: 15s
- Write timeout default: 15s

If any timer expires, the session closes both sockets. Backend-side I/O errors are also recorded as backend failures for the circuit breaker.

Metrics counters include separate counts for connect/read/write timeouts.

## Layer 7 Sticky Sessions (Session Persistence)

Sticky routing is enabled through config (`sticky.enabled=true`).

- First preference: configured HTTP header (`sticky.header`)
- Second preference: cookie `LBSTICKY`
- Fallback: client IP

If a sticky backend becomes unavailable, the balancer reassigns the key to the next healthy backend.

## TLS/SSL Termination

Enable TLS in config:

- `tls.enabled: true`
- `tls.cert_file: path/to/server.crt`
- `tls.key_file: path/to/server.key`

The balancer terminates TLS at the edge and forwards plain TCP to backend workers.

## Metrics Endpoint

A lightweight HTTP endpoint exposes runtime stats (default `127.0.0.1:9090`).

Example:

```bash
curl http://127.0.0.1:9090/
```

Response fields include:

- `active_sessions`
- `session_total`
- `timeout_connect`
- `timeout_read`
- `timeout_write`
- `forced_close_total`
- `backends[]` with health/circuit/failure state

## Graceful Shutdown and Signals

- `SIGINT` and `SIGTERM` are handled using `asio::signal_set` in `src/main.cpp`.
- On signal, the balancer enters drain mode:
   - Stops accepting new clients.
   - Waits up to `shutdown.drain_timeout_seconds` for active sessions to finish.
   - Force-closes remaining sessions after timeout.
   - Joins health-check thread.
   - Stops io context.

This allows controlled process termination in production environments.

## Build on Ubuntu

Install dependencies:

```bash
sudo apt update
sudo apt install -y build-essential cmake libasio-dev libssl-dev nlohmann-json3-dev
```

Build:

```bash
cmake -S . -B build
cmake --build build -j
```

Run:

```bash
./build/layer4_lb config/config.json
```

Validate config without starting the server:

```bash
./build/layer4_lb --check-config config/config.json
```

You can also validate YAML:

```bash
./build/layer4_lb --check-config config/lb.yaml
```

Show CLI help:

```bash
./build/layer4_lb --help
```

Print share-ready endpoints:

```bash
./build/layer4_lb --print-endpoints config/config.json
```

## Render Hosting

This project is ready to deploy to Render as a Docker Web Service.

Render will inject the public `PORT` automatically, so the balancer listens on that port at runtime.

Deploy flow:

1. Push this repository to GitHub.
2. Create a new Render Web Service.
3. Choose the repo and select Docker.
4. Render will build from the included `Dockerfile` and `render.yaml`.
5. After deploy, share the public URL Render gives you.

If you want a one-line summary for chat after deploy:

```bash
./build/layer4_lb --print-endpoints config/config.json
```

On Render, the app URL will come from `RENDER_EXTERNAL_URL`.

## Frontend Team Handoff

Use this exact flow before sharing the endpoint:

1. Update `config/config.json` with real backend IPs/ports.
2. Run config preflight check:
   - `./build/layer4_lb --check-config config/config.json`
3. Start the balancer:
   - `./build/layer4_lb config/config.json`
4. Share with frontend team:
   - App URL: `http://<your-laptop-ip>:8080`
   - JSON status: `http://<your-laptop-ip>:9090/`
   - Prometheus metrics: `http://<your-laptop-ip>:9090/metrics`

If you need a single copy-paste summary for chat, run:

```bash
./build/layer4_lb --print-endpoints config/config.json
```

## Quick Backend Example (FastAPI)

Terminal 1:

```bash
uvicorn examples.fastapi_backend:app --host 127.0.0.1 --port 8001
```

Terminal 2:

```bash
PORT=8002 uvicorn examples.fastapi_backend:app --host 127.0.0.1 --port 8002
```

Then send requests to the load balancer:

```bash
curl http://127.0.0.1:8080/
```

With current defaults, backend `8001` has weight 3 and backend `8002` has weight 1.

## File Layout

- `CMakeLists.txt`
- `include/backend_pool.hpp`
- `include/config.hpp`
- `include/load_balancer.hpp`
- `include/metrics_server.hpp`
- `src/backend_pool.cpp`
- `src/config.cpp`
- `src/load_balancer.cpp`
- `src/metrics_server.cpp`
- `src/main.cpp`
- `config/config.json`
- `config/lb.yaml`
- `config/lb.json`
- `examples/fastapi_backend.py`
