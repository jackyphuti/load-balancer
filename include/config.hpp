#pragma once

#include "backend_pool.hpp"
#include "load_balancer.hpp"

#include <optional>
#include <string>
#include <vector>

namespace l4lb {

struct ListenerConfig {
    std::string host{"0.0.0.0"};
    unsigned short port{8080};
};

struct MetricsConfig {
    std::string host{"127.0.0.1"};
    unsigned short port{9090};
};

struct ShutdownConfig {
    int drain_timeout_seconds{10};
};

struct StickyConfig {
    bool enabled{false};
    std::string header{"x-session-id"};
};

struct TlsConfig {
    bool enabled{false};
    std::string cert_file;
    std::string key_file;
};

struct AppConfig {
    ListenerConfig listen;
    MetricsConfig metrics;
    ShutdownConfig shutdown;
    SessionTimeoutConfig timeouts;
    CircuitBreakerConfig circuit_breaker;
    StickyConfig sticky;
    TlsConfig tls;
    std::vector<BackendConfig> backends;
};

AppConfig load_config_file(const std::string& file_path);

}  // namespace l4lb
