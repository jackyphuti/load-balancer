#pragma once

#include <asio/ip/tcp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace l4lb {

using asio::ip::tcp;

struct CircuitBreakerConfig {
    int failure_threshold{3};
    std::chrono::seconds open_for{30};
};

struct BackendConfig {
    tcp::endpoint endpoint;
    int weight{1};
    bool t{false};
};

struct BackendState {
    std::string name;
    tcp::endpoint endpoint;
    int weight{1};
    bool t{false};
    std::atomic_bool healthy{true};
    std::atomic_int consecutive_failures{0};
    std::atomic_bool circuit_open{false};
    std::atomic<long long> open_until_ms{0};
};

struct BackendSnapshot {
    std::string name;
    std::string host;
    unsigned short port{0};
    int weight{1};
    bool t{false};
    bool healthy{false};
    bool circuit_open{false};
    int consecutive_failures{0};
};

class BackendPool {
public:
    explicit BackendPool(std::vector<BackendConfig> backends, CircuitBreakerConfig cb_cfg = {});

    std::optional<std::shared_ptr<BackendState>> select_weighted_round_robin_healthy();
    std::optional<std::shared_ptr<BackendState>> select_backend(const std::optional<std::string>& sticky_key);
    void mark_backend_success(const std::shared_ptr<BackendState>& backend);
    void mark_backend_failure(const std::shared_ptr<BackendState>& backend);
    void replace_backends(std::vector<BackendConfig> backends);

    const std::vector<std::shared_ptr<BackendState>>& all() const;
    std::vector<BackendSnapshot> snapshot() const;

private:
    static long long now_ms();
    bool is_selectable(const std::shared_ptr<BackendState>& backend);

    std::vector<std::shared_ptr<BackendState>> backends_;
    std::vector<std::size_t> weighted_ring_;
    std::size_t next_ring_index_{0};
    CircuitBreakerConfig cb_cfg_;
    std::unordered_map<std::string, std::size_t> sticky_map_;
    mutable std::mutex mtx_;
};

}  // namespace l4lb
