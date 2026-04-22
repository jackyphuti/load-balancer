 Layer 4/7 Load Balancer (Asio, C++)

This project is a production-oriented TCP load balancer with:

- Weighted round-robin
- Health checks + circuit breaker
- Connection/read/write timeouts
- Drain-time graceful shutdown
- Dynamic backend configuration from JSON (`nlohmann/json`)
- TLS termination (client-side)
- Sticky session persistence (header/cookie/IP fallback)
- HTTP metrics endpoint

 System Architecture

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
